// SPDX-License-Identifier: AGPL-3.0-or-later
#include "juce/agent_worker.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace {

using namespace adi::control;
using namespace std::chrono_literals;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Predicate>
void eventually(Predicate done, const char* message) {
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error(message);
        std::this_thread::sleep_for(1ms);
    }
}

AgentWorkerBinding binding(std::uint64_t attachment, std::string model = "fixture") {
    AgentWorkerBinding target;
    target.project = "same-project-handle";
    target.attachment = attachment;
    target.launch.provider.kind = AgentProviderKind::Faux;
    target.launch.provider.model = std::move(model);
    return target;
}

class Fixture {
public:
    AgentWorkerActions actions() {
        return {
            [this](const AgentWorkerBinding& target, std::stop_token) {
                const std::lock_guard lock(mutex_);
                calls_.push_back("check " + target.launch.provider.model);
                return consent_ ? AgentCheck{AgentReadiness::Ready, {}} :
                                  AgentCheck{AgentReadiness::ConsentRequired, "approval required"};
            },
            [this](const AgentWorkerBinding& target, std::string text, RunOrigin origin, std::stop_token stop) {
                std::unique_lock lock(mutex_);
                const auto source = origin == RunOrigin::MarkerPrompt ? "marker " : "ask ";
                calls_.push_back(source + text + " " + target.launch.provider.model);
                if (text == "hold") {
                    if (!changed_.wait_for(lock, stop, 5s, [this] { return released_; })) {
                        if (stop.stop_requested()) ++stopped_;
                        return AgentRunResult{{}, {}, "cancelled"};
                    }
                }
                return AgentRunResult{{}, std::move(text), "completed"};
            },
            [this](const AgentWorkerBinding& target, std::string_view proposal, std::stop_token) {
                const std::lock_guard lock(mutex_);
                calls_.push_back("again " + std::string(proposal) + " " + target.launch.provider.model);
                return AgentRunResult{{}, "rechecked", "completed"};
            },
        };
    }

    std::vector<std::string> calls() const {
        const std::lock_guard lock(mutex_);
        return calls_;
    }

    int stopped() const {
        const std::lock_guard lock(mutex_);
        return stopped_;
    }

    void allow() {
        const std::lock_guard lock(mutex_);
        consent_ = true;
    }

    void release() {
        {
            const std::lock_guard lock(mutex_);
            released_ = true;
        }
        changed_.notify_all();
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable_any changed_;
    std::vector<std::string> calls_;
    bool consent_ = false;
    bool released_ = false;
    int stopped_ = 0;
};

void explicitAndSequential() {
    Fixture fixture;
    AgentWorker worker(fixture.actions());
    worker.bind(binding(1));
    require(fixture.calls().empty() && !worker.ask("draft") && !worker.askAgain("cs-first"),
            "binding and drafts start no provider and accept no request before a matched check");
    require(worker.check(), "queue an explicit provider check");
    eventually([&] { return worker.readiness().state == AgentReadiness::ConsentRequired; },
               "the check exposes the consent gate");
    require(!worker.ask("before consent") && !worker.askAgain("cs-first") && fixture.calls().size() == 1,
            "a consent question does not start or retry work");

    fixture.allow();
    require(worker.check(), "explicitly retry the check after the owner resolved consent");
    eventually([&] { return worker.readiness().canAnswer(); }, "the approved binding becomes ready");
    require(worker.ask("hold", RunOrigin::MarkerPrompt), "queue a marker request with its trusted origin");
    eventually([&] { return fixture.calls().size() == 3; }, "the first request reached its worker");
    require(worker.askAgain("cs-first") && fixture.calls().size() == 3,
            "Ask Again queues behind rather than racing an active Ask");
    fixture.release();

    std::vector<AgentWorkerCompletion> received;
    eventually([&] {
        for (auto& completion : worker.takeCompletions()) received.push_back(std::move(completion));
        return received.size() == 2;
    }, "both serial completions are delivered");
    require(received[0].result.answer == "hold" && !received[0].askAgain &&
                received[1].result.answer == "rechecked" && received[1].askAgain,
            "completion order and request origin are preserved");
    const auto calls = fixture.calls();
    require(calls == std::vector<std::string>{"check fixture", "check fixture", "marker hold fixture", "again cs-first fixture"},
            "a matched explicit Check, Ask and Ask Again are the only provider calls");
}

void missingRunConsentKeepsCheckedBinding() {
    int asks = 0;
    int checks = 0;
    const std::string question = "Exact question   with  spacing";
    AgentWorker worker(AgentWorkerActions{
        [&](const AgentWorkerBinding&, std::stop_token) {
            ++checks;
            return AgentCheck{AgentReadiness::Ready, {}};
        },
        [&](const AgentWorkerBinding&, std::string text, RunOrigin, std::stop_token) {
            if (++asks == 1) return AgentRunResult{{}, {}, "consent_required"};
            return AgentRunResult{{}, std::move(text), "completed"};
        },
        [](const AgentWorkerBinding&, std::string_view, std::stop_token) {
            return AgentRunResult{{}, {}, "consent_required"};
        },
    });
    worker.bind(binding(1));
    require(worker.check(), "check the provider once");
    eventually([&] { return worker.readiness().canAnswer(); }, "provider check completed");
    require(worker.ask(question), "submit the direct request");
    const auto complete = [&] {
        std::vector<AgentWorkerCompletion> results;
        eventually([&] {
            results = worker.takeCompletions();
            return !results.empty();
        }, "the worker published a completion");
        return std::move(results.front());
    };
    const auto denied = complete();
    require(denied.result.reason == "consent_required" && denied.consentRetryText == question &&
                !denied.askAgain && worker.readiness().canAnswer(),
            "missing request consent returns exact retry text and preserves the completed Check");
    require(worker.askAgain("cs-retry"), "Ask Again requires no repeated Check");
    const auto again = complete();
    require(again.askAgain && again.result.reason == "consent_required" && !again.consentRetryText &&
                worker.readiness().canAnswer(),
            "a blocked Ask Again retains readiness without exposing its text");
    require(worker.ask(question), "the direct request can be retried explicitly");
    const auto retried = complete();
    require(retried.result.answer == question && !retried.consentRetryText && asks == 2 && checks == 1,
            "the explicit retry succeeds without a new Check or a successful request draft");
}

void rebindAndShutdown() {
    Fixture fixture;
    fixture.allow();
    {
        AgentWorker worker(fixture.actions());
        worker.bind(binding(1));
        require(worker.check(), "queue the first attachment's Check");
        eventually([&] { return worker.readiness().canAnswer(); }, "first attachment becomes ready");
        require(worker.ask("hold"), "start work on the first attachment");
        eventually([&] { return fixture.calls().size() == 2; }, "old Ask is active");
        require(worker.askAgain("cs-old"), "an old request is queued");

        worker.bind(binding(2));
        require(!worker.readiness().canAnswer() && !worker.ask("wrong attachment"),
                "reopening the same handle requires proof for its new attachment");
        require(worker.check(), "the new explicit check can queue while old work cancels");
        eventually([&] { return worker.readiness().canAnswer() && fixture.stopped() == 1; },
                   "the old work stops before the new check completes");
        require(worker.takeCompletions().empty() && fixture.calls().size() == 3,
                "a stale closure cannot submit a queued request or publish a later result");

        worker.bind(binding(2));
        require(worker.readiness().canAnswer(), "a repeated binding does not cause another provider probe");
        worker.bind(binding(2, "replacement-model"));
        require(!worker.readiness().canAnswer() && !worker.askAgain("cs-old"),
                "changing a launch invalidates approval without starting a provider");
        require(worker.check(), "explicitly check the new launch");
        eventually([&] { return worker.readiness().canAnswer(); }, "the replacement model becomes ready");
        require(worker.ask("hold"), "start an operation to interrupt on destruction");
        eventually([&] { return fixture.calls().size() == 5; }, "replacement Ask is active");
    }
    require(fixture.stopped() == 2, "destruction stops and joins the active worker");
}

} // namespace

int main() {
    try {
        explicitAndSequential();
        missingRunConsentKeepsCheckedBinding();
        rebindAndShutdown();
        std::puts("PASS: trusted agent worker Check, Ask, Ask Again and cancellation");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
