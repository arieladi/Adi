// SPDX-License-Identifier: AGPL-3.0-or-later
#include "juce/app_control.hpp"

#include "adi/control/agent_runtime.hpp"
#include "adi/control/agent_stop.hpp"
#include "adi/control/browser_catalogue.hpp"
#include "adi/control/jobs.hpp"
#include "adi/control/live_project.hpp"
#include "adi/control/loopback_listener.hpp"
#include "adi/control/mcp.hpp"
#include "adi/device_presets.hpp"
#include "adi/ui/plugin_scan.hpp"
#include "adi/version.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>

namespace adi::control {
namespace {

std::int64_t nowMicros() {
    using namespace std::chrono;
    return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
}

using SessionId = LoopbackListener::SessionId;
using Reply = LoopbackListener::Reply;
using Cancel = LoopbackListener::Cancel;

struct AgentToolReply {
    std::mutex mutex;
    std::condition_variable_any ready;
    std::optional<Outcome> outcome;
};

struct McpWork {
    Incoming frame;
    Reply reply;
    std::uint64_t receivedAgentEpoch = 0;
    std::atomic<CallState> state{CallState::Pending};
};

struct Client {
    McpEndpoint::Session mcp;
    std::mutex mutex;
    std::condition_variable_any ready;
    std::deque<std::shared_ptr<McpWork>> queue;
    // Joins before the other fields are destroyed.
    std::jthread worker;
};

}  // namespace

class AppControl::Impl {
public:
    Impl(Executor owner, AppControlOptions config, ServiceOptions serviceOptions)
        : options(std::move(config)),
          currentTier(options.tier), currentMaxOps(options.limits.maxOps), currentMinute(options.maxOpsPerMinute),
          currentAgentToolTimeoutMs(std::max<std::int64_t>(1, options.agentToolTimeout.count())),
          service([owner = std::move(owner), alive = std::weak_ptr<int>(lifetime)](Task task) {
              owner([alive, task = std::move(task)] { if (alive.lock()) task(); });
          }, grants, std::move(serviceOptions)),
          queue(randomChangesetId, [this](const QueuedChangeset& entry, bool initial,
                                          std::string_view actor, std::string_view source) {
              const auto state = initial ? Review::AwaitingReview : entry.state;
              const auto text = initial ? dumpJson(changesetJson(entry.changeset)) : std::string{};
              (void)history.append(entry.projectUuid,
                  {initial ? AgentLogKind::Proposal : AgentLogKind::ProposalOutcome, entry.id, text,
                   std::string(toString(state)), std::string(actor), std::string(source)});
          }),
          context{projects, queue, options.limits, nowMicros, {}, "adi", kVersion, "control"},
          agent(ledger, jobs, [this](ConsentRequest question) { ask(std::move(question)); }, &history),
          mcp(service, projects, {"adi", "ADI", kVersion}) {
        if (!agentCredential.empty()) grants.grant(agentCredential, Tier::Apply);
        context.appTier = [this] { return currentTier.load(); };
        context.readLimits = [this] { return adi::agent::Limits{currentMaxOps.load()}; };
        context.maxOpsPerMinute = [this] { return currentMinute.load(); };
        // Match LoopbackListener::kFrameBytes so methods enforce the real wire
        // frame budget (after MCP escaping and doubling) before consent/queueing.
        context.maxResponseBytes = LoopbackListener::kFrameBytes;
        context.consentLedger = &ledger;
        context.jobs = &jobs;
        context.agentWrites = &agentWrites;
        context.askConsent = [this](ConsentRequest question) { ask(std::move(question)); };
        context.browserCatalogue = [this] {
            std::lock_guard lock(catalogueMutex);
            return catalogue;
        };
        publishCatalogue();
        registerControlMethods(service, context);
    }

    void ask(ConsentRequest question) {
        std::lock_guard lock(questionMutex);
        if (questions.size() < 64) questions.push_back(std::move(question));
    }

    void publishCatalogue() {
        auto next = std::make_shared<const BrowserCatalogue>(plugins, presets);
        {
            std::lock_guard lock(catalogueMutex);
            catalogue.swap(next);
        }
    }

    Outcome agentTool(const Principal& who, std::string_view method, const Json& args,
                      const RequestMeta& meta, std::stop_token stop) {
        if (stop.stop_requested()) return Outcome::fail(errc::AgentStopped, "the agent run stopped");
        const auto timeout = std::chrono::milliseconds{currentAgentToolTimeoutMs.load()};
        RequestMeta callMeta = meta;
        if (!callMeta.deadlineMs) callMeta.deadlineMs = timeout.count();
        auto response = std::make_shared<AgentToolReply>();
        auto pending = service.call(who, method, args, callMeta, [response](Outcome value) {
            {
                std::lock_guard lock(response->mutex);
                response->outcome = std::move(value);
            }
            response->ready.notify_one();
        });
        std::unique_lock lock(response->mutex);
        const auto done = [&] { return response->outcome.has_value(); };
        if (!response->ready.wait_for(lock, stop, timeout, done)) {
            const bool abandoned = pending->abandon();
            if (stop.stop_requested())
                return Outcome::fail(errc::AgentStopped, "the agent run stopped");
            if (abandoned)
                return Outcome::fail(errc::DeadlinePassed,
                                     "the agent tool call ended while waiting for ADI");
            // The owner thread already took the call; a write may already have
            // committed, so wait for its real outcome unless the run stops.
            if (!response->ready.wait(lock, stop, done))
                return Outcome::fail(errc::AgentStopped, "the agent run stopped");
        }
        return std::move(*response->outcome);
    }

    ~Impl() {
        stop();
        attach(nullptr);
        lifetime.reset();
    }

    bool start(std::string& error) {
        if (listener) return true;
        auto token = makeSessionToken();
        // Identify the pairing independently of its bearer token.
        const auto pairing = makeSessionToken();
        if (token.empty() || pairing.empty()) {
            error = "could not generate the control session token";
            return false;
        }
        service.audit().registerSecret(token);
        auto next = std::make_unique<LoopbackListener>(
            LoopbackOptions{options.port, token, options.allowedOrigins},
            [this](LoopbackRoute route, SessionId id, std::string_view frame, Reply reply) {
                return dispatch(route, id, frame, std::move(reply));
            },
            [this, pairing](LoopbackRoute route, SessionId id, bool connected) {
                connection(route, id, connected, pairing);
            });
        if (!next->start(error)) return false;
        SessionDiscovery record{next->port(), std::move(token)};
        if (options.writeDiscoveryFile && !discovery.publish(record)) {
            next->stop();
            error = "could not publish the control session discovery file";
            return false;
        }
        activePairing = pairing;
        activeSession = std::move(record);
        listener = std::move(next);
        return true;
    }

    void stop() {
        discovery.reset();
        if (listener) listener->stop();
        listener.reset();
        activeSession.reset();
        activePairing.clear();
        // Retire grants when the pairing can no longer reconnect.
        for (const auto& request : pairingGrants) (void)ledger.revoke(request);
        pairingGrants.clear();
        std::lock_guard lock(questionMutex);
        questions.clear();
    }

    void attach(ui::ProjectDocument* doc) {
        if (doc && live && live->matches(*doc)) return;
        if (live) live->detach();
        projects.clear();
        live.reset();
        if (doc) {
            std::string error;
            live = LiveProject::open(*doc, error);
            projects.add(live);
        }
    }

    void connection(LoopbackRoute route, SessionId id, bool connected, const std::string& pairing) {
        if (connected) {
            auto client = std::make_shared<Client>();
            auto credential = makeSessionToken();
            if (credential.empty()) return;
            client->mcp.credential = std::move(credential);
            const auto scope = (route == LoopbackRoute::Mcp ? "loopback:mcp:" : "loopback:rpc:") + pairing;
            client->mcp.readDestination = std::make_shared<ConsentDestination>(
                ConsentDestination{scope, "external control client", true, id});
            if (route == LoopbackRoute::Mcp) {
                client->worker = std::jthread([this, entry = client.get()](std::stop_token stop) {
                    runMcp(*entry, stop);
                });
            }
            {
                std::lock_guard lock(clientMutex);
                grants.grant(client->mcp.credential, std::min(currentTier.load(), Tier::Propose));
                clients.emplace(id, std::move(client));
            }
            service.audit().record({service.now(), "connect", "external control client", "", 0, "loopback"});
            return;
        }
        std::shared_ptr<Client> client;
        {
            std::lock_guard lock(clientMutex);
            auto found = clients.find(id);
            if (found == clients.end()) return;
            client = std::move(found->second);
            clients.erase(found);
            grants.revoke(client->mcp.credential);
        }
        client->worker.request_stop();
        service.audit().record({service.now(), "disconnect", "external control client", "", 0, "loopback"});
    }

    Cancel dispatch(LoopbackRoute route, SessionId id, std::string_view frame, Reply reply) {
        const auto receivedAgentEpoch = agentWrites.generation();
        std::shared_ptr<Client> client;
        {
            std::lock_guard lock(clientMutex);
            if (auto found = clients.find(id); found != clients.end()) client = found->second;
        }
        auto message = parseMessage(frame, {245760, 64});
        if (!client) {
            reply(encodeError(message.id, {errc::NotGranted, "not granted", nullptr}));
            return {};
        }
        if (route == LoopbackRoute::Mcp) {
            auto work = std::make_shared<McpWork>();
            work->frame = std::move(message);
            work->reply = std::move(reply);
            work->receivedAgentEpoch = receivedAgentEpoch;
            {
                std::lock_guard lock(client->mutex);
                client->queue.push_back(work);
            }
            client->ready.notify_one();
            return [work] {
                auto pending = CallState::Pending;
                return work->state.compare_exchange_strong(pending, CallState::Abandoned);
            };
        }
        if (message.kind == Incoming::Kind::Invalid) {
            reply(encodeError(message.id, message.error));
            return {};
        }
        if (message.kind != Incoming::Kind::Request) {
            reply(std::nullopt);
            return {};
        }
        RpcError error;
        auto meta = parseMeta(message.meta, error);
        if (!meta) {
            reply(encodeError(message.id, error));
            return {};
        }
        meta->deadlineMs = std::min(meta->deadlineMs.value_or(10000), std::int64_t{10000});
        meta->readDestination = client->mcp.readDestination;
        meta->receivedAgentEpoch = receivedAgentEpoch;
        auto pending = service.call({client->mcp.credential, "external control client"},
                                    message.method, message.params, *meta,
                                    [id = std::move(message.id), reply = std::move(reply)](Outcome out) {
            reply(out.error ? encodeError(id, *out.error) : encodeResult(id, out.result));
        });
        return [pending = std::move(pending)] { return pending->abandon(); };
    }

    void runMcp(Client& client, std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::shared_ptr<McpWork> work;
            {
                std::unique_lock lock(client.mutex);
                if (!client.ready.wait(lock, stop, [&] { return !client.queue.empty(); })) return;
                work = std::move(client.queue.front());
                client.queue.pop_front();
            }
            auto pending = CallState::Pending;
            if (!work->state.compare_exchange_strong(pending, CallState::Taken)) continue;
            client.mcp.receivedAgentEpoch = work->receivedAgentEpoch;
            work->reply(mcp.handle(work->frame, client.mcp, stop));
        }
    }

    AppControlOptions options;
    std::atomic<Tier> currentTier;
    std::atomic<std::size_t> currentMaxOps, currentMinute;
    std::atomic<std::int64_t> currentAgentToolTimeoutMs;
    const std::string agentCredential = makeSessionToken();
    std::shared_ptr<int> lifetime = std::make_shared<int>(0);
    GrantTable grants;
    Service service;
    ProjectSet projects;
    AgentLog history;
    ChangesetQueue queue;
    JobBook jobs;
    AgentWriteGate agentWrites;
    ConsentLedger ledger;
    ui::PluginListing plugins;
    std::optional<std::uint64_t> pluginRevision;
    std::vector<preset::Entry> presets;
    // The owner publishes immutable snapshots for control workers to read.
    std::mutex catalogueMutex;
    std::shared_ptr<const BrowserCatalogue> catalogue;
    ControlContext context;
    AgentRuntime agent;
    McpEndpoint mcp;
    SessionDiscoveryFile discovery;
    std::optional<SessionDiscovery> activeSession;
    std::string activePairing;
    std::vector<ConsentRequest> pairingGrants;
    std::mutex clientMutex;
    std::unordered_map<SessionId, std::shared_ptr<Client>> clients;
    std::mutex questionMutex;
    std::vector<ConsentRequest> questions;
    std::shared_ptr<LiveProject> live;
    std::unique_ptr<LoopbackListener> listener;
};

AppControl::AppControl(Executor owner, AppControlOptions options, ServiceOptions serviceOptions)
    : impl_(std::make_unique<Impl>(std::move(owner), std::move(options), std::move(serviceOptions))) {}

AppControl::~AppControl() = default;
bool AppControl::start(std::string& error) { return impl_->start(error); }
void AppControl::stop() { impl_->stop(); }
std::string AppControl::syncListener(bool enabled) {
    if (!enabled) {
        stop();
        return {};
    }
    std::string error;
    if (!start(error)) return "Control API could not start. " + error;
    return {};
}
void AppControl::configure(AppControlOptions options) {
    const bool listenerChanged = impl_->options.port != options.port ||
                                 impl_->options.allowedOrigins != options.allowedOrigins ||
                                 impl_->options.writeDiscoveryFile != options.writeDiscoveryFile;
    if (listenerChanged) impl_->stop();
    impl_->options = std::move(options);
    impl_->currentTier.store(impl_->options.tier);
    impl_->currentMaxOps.store(impl_->options.limits.maxOps);
    impl_->currentMinute.store(impl_->options.maxOpsPerMinute);
    impl_->currentAgentToolTimeoutMs.store(std::max<std::int64_t>(1, impl_->options.agentToolTimeout.count()));
    if (!listenerChanged) {
        const auto liveTier = std::min(impl_->options.tier, Tier::Propose);
        std::lock_guard lock(impl_->clientMutex);
        for (const auto& item : impl_->clients)
            impl_->grants.grant(item.second->mcp.credential, liveTier);
    }
}
std::optional<SessionDiscovery> AppControl::session() const { return impl_->activeSession; }
void AppControl::attach(ui::ProjectDocument* doc) { impl_->attach(doc); }

void AppControl::setCataloguePlugins(const ui::PluginScan& scan) {
    if (impl_->pluginRevision == scan.listed) return;
    impl_->plugins = scan.listing;
    impl_->publishCatalogue();
    impl_->pluginRevision = scan.listed;
}

void AppControl::setCataloguePresets(std::span<const preset::Entry> entries) {
    impl_->presets.assign(entries.begin(), entries.end());
    impl_->publishCatalogue();
}

void AppControl::tick(ui::ProjectDocument* doc) {
    impl_->attach(doc);
    if (!impl_->activeSession) return;
    if (impl_->live) impl_->live->publishTelemetry(impl_->service.now());
}

std::vector<ConsentRequest> AppControl::takeConsentQuestions() {
    std::lock_guard lock(impl_->questionMutex);
    return std::exchange(impl_->questions, {});
}

bool AppControl::answerConsent(const ConsentRequest& request, ConsentTerm term) {
    const auto& destination = request.destination;
    if (destination.externalMcp && destination.connectionInstance != 0) {
        const auto& pairing = impl_->activePairing;
        if (pairing.empty() || (destination.connection != "loopback:mcp:" + pairing &&
                                destination.connection != "loopback:rpc:" + pairing))
            return false;
        auto& scopes = impl_->pairingGrants;
        if (std::none_of(scopes.begin(), scopes.end(), [&](const ConsentRequest& other) {
                return other.projectUuid == request.projectUuid &&
                       other.destination.connection == destination.connection &&
                       other.destination.connectionInstance == destination.connectionInstance &&
                       other.capability == request.capability;
            }))
            scopes.push_back(request);
    }
    return impl_->ledger.grant(request, term, nowMicros() / 1'000'000);
}

std::vector<QueuedChangeset> AppControl::proposals() const {
    impl_->queue.expire(impl_->service.now());
    return impl_->queue.forReview();
}

JobBook& AppControl::jobs() { return impl_->jobs; }

AgentStopReport AppControl::stopAgent(std::string surface) {
    impl_->agentWrites.stop();
    AgentStopReport report;
    report.atUtcMicros = nowMicros();
    report.surface = std::move(surface);
    report.cancelledJobs = impl_->jobs.stopAgentJobs();
    const auto rejected = impl_->queue.rejectPending(report.surface);
    report.rejectedProposals = rejected.size();
    std::unordered_map<std::string, std::vector<std::string>> byProject;
    if (impl_->live) byProject.try_emplace(impl_->live->projectUuid());
    for (const auto& item : rejected) byProject[item.projectUuid].push_back(item.id);
    for (const auto& [uuid, proposals] : byProject) {
        const auto details = dumpJson({{"rejectedProposals", proposals}, {"jobsSignalled", report.cancelledJobs}});
        (void)impl_->history.append(uuid, {AgentLogKind::StopPress, {}, details, {},
                                           std::string(toString(report.actor)), report.surface});
    }
    return report;
}

void AppControl::rearmAgent() {
    impl_->jobs.rearmAgentJobs();
    impl_->agentWrites.rearm();
}

bool AppControl::agentStopped() const { return impl_->agentWrites.stopped(); }

AgentCheck AppControl::checkAgent(const AgentLaunch& launch, std::string_view project) {
    const auto active = impl_->projects.find(project);
    return active ? impl_->agent.check(launch, active->projectUuid()) : AgentCheck{};
}

AgentCheck AppControl::agentReadiness(std::string_view project) const {
    const auto active = impl_->projects.find(project);
    return active ? impl_->agent.readiness(active->projectUuid()) : AgentCheck{};
}

AgentRunResult AppControl::runAgent(const AgentLaunch& launch, std::string_view project,
                                     std::string request, RunOrigin origin) {
    const auto epoch = impl_->agentWrites.generation();
    const auto active = impl_->projects.find(project);
    if (!active) return {{}, {}, "project_unavailable"};
    if (impl_->agentCredential.empty()) return {{}, {}, "unavailable"};
    const Principal who{impl_->agentCredential, "ADI agent"};
    return impl_->agent.run(launch, "adi-agent", active->projectUuid(), active->handle(), std::move(request),
                           origin, [&](std::string_view method, const Json& args, RequestMeta meta,
                                       std::stop_token stop) {
        meta.receivedAgentEpoch = epoch;
        meta.boundProject = active;
        return impl_->agentTool(who, method, args, meta, stop);
    });
}

std::optional<std::vector<AgentLogEntry>> AppControl::agentHistory(
    std::string_view project, std::int64_t afterSequence, std::size_t maximum) const {
    const auto active = impl_->projects.find(project);
    if (!active) return std::nullopt;
    return impl_->history.read(active->projectUuid(), afterSequence, maximum);
}

agent::ApplyResult AppControl::review(std::string_view id, bool approve) {
    if (approve && agentStopped()) return {false, agent::Refusal::Invalid, "agent writes are stopped"};
    auto entries = proposals();
    const auto entry = std::find_if(entries.begin(), entries.end(), [id](const QueuedChangeset& e) {
        return e.id == id;
    });
    if (entry == entries.end()) return {false, agent::Refusal::Invalid, "the proposal is no longer awaiting review"};
    if (!approve) {
        const bool changed = impl_->queue.setState(id, entry->credential, Review::Rejected, "user", "review");
        return {changed, changed ? agent::Refusal::None : agent::Refusal::Invalid, {}};
    }
    const auto project = entry->projectAccess.lock();
    if (!project || !impl_->projects.contains(project))
        return {false, agent::Refusal::ReadOnly, "the proposal's original project is no longer open"};
    auto result = project->applyChangeset(entry->changeset, adi::agent::Limits{impl_->currentMaxOps.load()});
    if (result.ok) {
        impl_->queue.setState(id, entry->credential, Review::Applied, "user", "review");
    } else {
        const auto state = result.refusal == agent::Refusal::Stale ? "stale" : "apply_refused";
        (void)impl_->history.append(entry->projectUuid,
            {AgentLogKind::ProposalOutcome, entry->id, {}, state, "user", "review"});
    }
    return result;
}

}  // namespace adi::control
