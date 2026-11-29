// SPDX-License-Identifier: AGPL-3.0-or-later
#include "juce/agent_worker.hpp"

#include "juce/app_control.hpp"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace adi::control {
namespace {

constexpr std::size_t kPending = 8;
constexpr std::size_t kCompletions = 32;
constexpr std::size_t kMaxRequest = 64 * 1024;

enum class Action { Check, Ask, AskAgain };

struct Request {
    Action action;
    std::string value = {};
    RunOrigin origin = RunOrigin::Direct;
};

bool equal(const std::optional<AgentWorkerBinding>& a, const std::optional<AgentWorkerBinding>& b) {
    if (!a || !b) return !a && !b;
    return a->project == b->project && a->attachment == b->attachment && sameAgentLaunch(a->launch, b->launch);
}

} // namespace

class AgentWorker::Impl {
public:
    explicit Impl(AgentWorkerActions actions) : actions_(std::move(actions)) {
        if (!actions_.check || !actions_.ask || !actions_.askAgain)
            throw std::invalid_argument("the agent worker needs its trusted callbacks");
        worker_ = std::jthread([this](std::stop_token stop) { work(stop); });
    }

    ~Impl() {
        cancel(true);
        worker_.request_stop();
        worker_.join();
    }

    void bind(std::optional<AgentWorkerBinding> binding) {
        if (binding && binding->project.empty()) binding.reset();
        std::optional<std::stop_source> active;
        {
            const std::lock_guard lock(mutex_);
            if (equal(binding_, binding)) return;
            binding_ = std::move(binding);
            active = invalidate(true);
        }
        if (active) active->request_stop();
    }

    void cancel(bool clearReadiness = false) {
        std::optional<std::stop_source> active;
        {
            const std::lock_guard lock(mutex_);
            active = invalidate(clearReadiness || checking_);
        }
        if (active) active->request_stop();
    }

    bool enqueue(Request request) {
        const std::lock_guard lock(mutex_);
        if (!binding_ || pending_.size() == kPending) return false;
        if (request.action == Action::Check) {
            if ((active_ && activeEpoch_ == epoch_) || !pending_.empty()) return false;
            readiness_ = {};
            checking_ = true;
        } else if (!readiness_.canAnswer()) {
            return false;
        }
        pending_.push_back(std::move(request));
        changed_.notify_one();
        return true;
    }

    AgentCheck readiness() const {
        const std::lock_guard lock(mutex_);
        return readiness_;
    }

    std::vector<AgentWorkerCompletion> takeCompletions() {
        const std::lock_guard lock(mutex_);
        std::vector<AgentWorkerCompletion> result;
        result.reserve(completions_.size());
        while (!completions_.empty()) {
            result.push_back(std::move(completions_.front()));
            completions_.pop_front();
        }
        return result;
    }

private:
    // The caller holds mutex_. Signal the returned source after releasing it:
    // stop callbacks may run synchronously and call back into their owner.
    std::optional<std::stop_source> invalidate(bool clearReadiness) {
        ++epoch_;
        pending_.clear();
        completions_.clear();
        checking_ = false;
        if (clearReadiness) readiness_ = {};
        return active_;
    }

    void work(std::stop_token stop) {
        for (;;) {
            std::unique_lock lock(mutex_);
            if (!changed_.wait(lock, stop, [this] { return !pending_.empty(); }) || stop.stop_requested()) return;
            auto request = std::move(pending_.front());
            pending_.pop_front();
            auto binding = *binding_;
            const auto epoch = epoch_;
            activeEpoch_ = epoch;
            const auto taskStop = active_.emplace().get_token();
            lock.unlock();

            AgentCheck check;
            AgentRunResult result;
            try {
                if (taskStop.stop_requested()) {
                    result.reason = "cancelled";
                } else if (request.action == Action::Check) {
                    check = actions_.check(binding, taskStop);
                } else if (request.action == Action::Ask) {
                    result = actions_.ask(binding, request.value, request.origin, taskStop);
                } else {
                    result = actions_.askAgain(binding, request.value, taskStop);
                }
            } catch (...) {
                check = {AgentReadiness::Unavailable, "the agent worker could not finish its check"};
                result.reason = "unavailable";
            }

            lock.lock();
            active_.reset();
            if (epoch != epoch_ || stop.stop_requested()) continue;
            if (request.action == Action::Check) {
                checking_ = false;
                readiness_ = std::move(check);
                continue;
            }
            if (result.reason == "unavailable" || result.reason == "provider_error" ||
                result.reason == "project_unavailable" || result.reason == "not_ready") {
                readiness_ = {AgentReadiness::Unavailable, {}};
            }
            if (!readiness_.canAnswer()) pending_.clear();
            if (completions_.size() == kCompletions) completions_.pop_front();
            std::optional<std::string> retryText;
            if (request.action == Action::Ask && request.origin == RunOrigin::Direct &&
                result.reason == "consent_required")
                retryText = std::move(request.value);
            completions_.push_back({request.action == Action::AskAgain, std::move(result), std::move(retryText)});
        }
    }

    AgentWorkerActions actions_;
    mutable std::mutex mutex_;
    std::condition_variable_any changed_;
    std::optional<AgentWorkerBinding> binding_;
    std::optional<std::stop_source> active_;
    std::deque<Request> pending_;
    std::deque<AgentWorkerCompletion> completions_;
    AgentCheck readiness_;
    std::uint64_t epoch_ = 0;
    std::uint64_t activeEpoch_ = 0;
    bool checking_ = false;
    std::jthread worker_;
};

AgentWorker::AgentWorker(AgentWorkerActions actions) : impl_(std::make_unique<Impl>(std::move(actions))) {}

AgentWorker::AgentWorker(AppControl& control) : AgentWorker(AgentWorkerActions{
    [&control](const AgentWorkerBinding& binding, std::stop_token stop) {
        return control.checkAgent(binding.launch, binding.project, stop);
    },
    [&control](const AgentWorkerBinding& binding, std::string text, RunOrigin origin, std::stop_token stop) {
        return control.runAgent(binding.launch, binding.project, std::move(text), origin, stop);
    },
    [&control](const AgentWorkerBinding& binding, std::string_view id, std::stop_token stop) {
        return control.askAgain(binding.launch, id, binding.project, stop);
    },
}) {}

AgentWorker::~AgentWorker() = default;

void AgentWorker::bind(std::optional<AgentWorkerBinding> binding) { impl_->bind(std::move(binding)); }
bool AgentWorker::check() { return impl_->enqueue({Action::Check}); }

bool AgentWorker::ask(std::string request, RunOrigin origin) {
    return !request.empty() && request.size() <= kMaxRequest &&
           impl_->enqueue({Action::Ask, std::move(request), origin});
}

bool AgentWorker::askAgain(std::string proposal) {
    return !proposal.empty() && proposal.size() <= 64 && impl_->enqueue({Action::AskAgain, std::move(proposal)});
}

void AgentWorker::cancel() { impl_->cancel(); }
AgentCheck AgentWorker::readiness() const { return impl_->readiness(); }
std::vector<AgentWorkerCompletion> AgentWorker::takeCompletions() { return impl_->takeCompletions(); }

} // namespace adi::control
