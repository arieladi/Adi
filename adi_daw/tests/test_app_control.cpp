// SPDX-License-Identifier: AGPL-3.0-or-later

#include "adi/control/agent_runtime.hpp"
#include "adi/control/mcp.hpp"
#include "adi/device_presets.hpp"
#include "adi/ui/plugin_scan.hpp"
#include "adi/ui/project_document.hpp"
#include "juce/app_control.hpp"
#include "temp_directory.hpp"

#ifndef CPPHTTPLIB_WEBSOCKET_MAX_PAYLOAD_LENGTH
#define CPPHTTPLIB_WEBSOCKET_MAX_PAYLOAD_LENGTH 245760
#endif
#ifndef CPPHTTPLIB_WEBSOCKET_CLOSE_TIMEOUT_SECOND
#define CPPHTTPLIB_WEBSOCKET_CLOSE_TIMEOUT_SECOND 1
#endif
#include <httplib.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

using namespace adi;
using namespace adi::control;
using namespace std::chrono_literals;
using Client = httplib::ws::WebSocketClient;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void useTestHome(const std::filesystem::path& path) {
#if defined(_WIN32)
    require(_wputenv_s(L"ADI_HOME", path.wstring().c_str()) == 0, "set isolated ADI_HOME");
#else
    require(setenv("ADI_HOME", path.c_str(), 1) == 0, "set isolated ADI_HOME");
#endif
}

/// Runs the same owner-thread tasks as MessageManager::callAsync, without a window.
class OwnerTurns {
public:
    void post(Task task) {
        {
            std::lock_guard lock(mutex_);
            tasks_.push_back(std::move(task));
        }
        changed_.notify_one();
    }

    Task takeFor(std::chrono::milliseconds timeout) {
        std::unique_lock lock(mutex_);
        if (!changed_.wait_for(lock, timeout, [this] { return !tasks_.empty(); })) return {};
        Task task = std::move(tasks_.front());
        tasks_.pop_front();
        return task;
    }

    template <class Call>
    auto roundTrip(Call call) {
        auto answer = std::async(std::launch::async, std::move(call));
        while (answer.wait_for(0ms) != std::future_status::ready)
            if (auto task = takeFor(10ms)) task();
        return answer.get();
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Task> tasks_;
};

Json request(int id, const char* method, Json params) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
}

Json callTool(int id, const char* name, const Json& arguments, const char* key) {
    return request(id, "tools/call", {{"name", name}, {"arguments", arguments},
        {"_meta", {{std::string(McpEndpoint::kMetaPrefix) + "idempotencyKey", key}}}});
}

Json exchangeFrame(Client& client, const Json& requestFrame) {
    std::string frame;
    require(client.send(dumpJson(requestFrame)), "send a WebSocket request");
    require(client.read(frame) == httplib::ws::Text, "receive its WebSocket reply");
    auto reply = Json::parse(frame);
    require(reply.at("id") == requestFrame.at("id"), "the reply matches the request id");
    return reply;
}

Json exchange(Client& client, const Json& requestFrame) {
    return exchangeFrame(client, requestFrame).at("result");
}

int toolError(const Json& reply) {
    return reply.value("isError", false)
        ? reply.at("structuredContent").at("error").at("code").get<int>() : 0;
}

bool needsConsent(const Json& reply) {
    return toolError(reply) == errc::ConsentRequired;
}

void approveDisclosure(AppControl& app, const std::string& uuid, ConsentData wanted) {
    auto questions = app.takeConsentQuestions();
    require(questions.size() == 1, "one consent question reached the owner");
    const auto& question = questions.front();
    require(question.projectUuid == uuid && question.destination.externalMcp &&
            question.capability == ConsentCapability::ProjectRead, "consent is bound to this project and external client");
    require(std::any_of(question.data.begin(), question.data.end(), [wanted](const ConsentItem& item) {
        return item.kind == wanted && item.bytes > 0;
    }), "the consent question lists the expected kind and size");
    require(app.answerConsent(question, ConsentTerm::ThisTime), "the owner approves the disclosure once");
}

Json helperReceive() {
    std::string line;
    if (!std::getline(std::cin, line)) return nullptr;
    return Json::parse(line, nullptr, false);
}

void helperSend(const Json& frame) {
    std::cout << dumpJson(frame) << std::endl;
}

int bindingHelper() {
    const auto start = helperReceive();
    if (!start.is_object()) return 2;
    const auto id = start.value("id", std::string{});
    if (start.value("type", std::string{}) == "check") {
        helperSend({{"type", "ready"}, {"id", id}, {"ok", true}});
        return 0;
    }
    if (start.value("type", std::string{}) != "run") return 3;
    const auto head = Json::parse(start.at("request").get_ref<const std::string&>(), nullptr, false);
    const auto refuses = [&](const char* name, const Json& args) {
        helperSend({{"type", "tool"}, {"id", id}, {"call", name}, {"name", name}, {"args", args}});
        const auto reply = helperReceive();
        return reply.is_object() && reply.value("call", std::string{}) == name &&
               reply.contains("error") && reply.at("error").value("code", 0) == errc::InvalidParams;
    };
    const Json edit = {{"baseHead", head}, {"request", "This proposal belongs to the original file"},
                       {"ops", Json::array({{{"op", "track.rename"},
                                             {"payload", {{"id", 101}, {"name", "Wrong helper file"}}}}})}};
    if (!refuses("changeset_propose", edit) || !refuses("project_read", Json::object()) ||
        !refuses("browser_catalog", Json::object())) {
        helperSend({{"type", "ended"}, {"id", id}, {"reason", "fixture_scope_failed"}});
        return 0;
    }
    helperSend({{"type", "answer"}, {"id", id}, {"text", "The original project closed"}});
    helperSend({{"type", "ended"}, {"id", id}, {"reason", "completed"}});
    return 0;
}

void testClientControls() {
    test::TempDirectory temp("app_control", "clients");
    useTestHome(temp.path() / "home");
    std::string error;
    auto document = ui::ProjectDocument::open(temp.path() / "Private song.adi", true, {}, error);
    if (!document) throw std::runtime_error("open Clients test project: " + error);
    const auto uuid = document->store().projectUuid();

    OwnerTurns owner;
    AppControlOptions options;
    options.writeDiscoveryFile = true;
    AppControl app([&owner](Task task) { owner.post(std::move(task)); }, std::move(options));
    require(app.clients().empty() && !app.session() && !app.rotateToken(error),
            "the Clients controls cannot start a disabled listener");
    app.attach(document.get());
    if (!app.start(error)) throw std::runtime_error("start Clients test listener: " + error);
    const auto initial = app.session();
    auto discovery = readSessionDiscovery();
    require(initial && discovery && discovery->token == initial->token && discovery->port == initial->port,
            "file pairing advertises the active session");
    const auto rpcUrl = [](std::uint16_t port) { return "ws://127.0.0.1:" + std::to_string(port) + "/rpc"; };
    const auto connect = [&](Client& client, const std::string& token) {
        client.set_bearer_token_auth(token);
        client.set_connection_timeout(2s);
        client.set_read_timeout(3s);
        return owner.roundTrip([&] { return static_cast<bool>(client.connect()); });
    };
    const auto call = [&](Client& client, const Json& frame) {
        return owner.roundTrip([&] { return exchangeFrame(client, frame); });
    };
    const auto describe = request(1, "system.describe", Json::object());
    Client first(rpcUrl(initial->port));
    require(connect(first, initial->token), "pair the first RPC connection");
    const auto description = call(first, describe).at("result");
    require(description.at("server").at("name") == "adi" &&
            description.at("projects").at(0).at("label") == "project" &&
            description.dump().find("Private song") == std::string::npos,
            "the app describes itself before consent without returning a project label");
    Client second(rpcUrl(initial->port));
    require(connect(second, initial->token) && call(second, describe).contains("result"),
            "pair an independent RPC connection");
    const auto connected = app.clients();
    require(connected.size() == 2 && connected[0].route == LoopbackRoute::Rpc &&
            connected[0].grant == Tier::Propose && connected[1].grant == Tier::Propose,
            "the owner sees both sessions and their initial grants");
    const auto firstId = connected[0].id;

    const auto read = request(2, "project.read", {{"project", uuid}});
    require(call(first, read).at("error").at("code") == errc::ConsentRequired,
            "being connected and granted cannot bypass project disclosure consent");
    auto questions = app.takeConsentQuestions();
    require(questions.size() == 1 && app.consentClient(questions.front()) == firstId,
            "one project disclosure reached the owner for the selected client");
    require(app.answerConsent(questions.front(), ConsentTerm::UntilRevoked) &&
            call(first, read).contains("result"), "the standing consent allows the project read");

    const auto proposal = request(3, "changeset.propose",
        {{"project", uuid}, {"request", "Create a track"}, {"baseHead", nullptr},
         {"ops", Json::array({{{"op", "track.create"},
                               {"payload", {{"id", 101}, {"kind", "audio"}, {"name", "New track"},
                                            {"index", 0}}}}})}});
    auto parked = std::async(std::launch::async, [&] { return exchangeFrame(first, proposal); });
    auto turn = owner.takeFor(3s);
    require(static_cast<bool>(turn), "a request is queued on the owner thread");
    require(app.revoke(firstId), "the owner revokes one live grant");
    turn();
    require(parked.get().at("error").at("code") == errc::NotGranted &&
            call(first, describe).at("error").at("code") == errc::NotGranted,
            "the parked request and the very next request both see revocation");
    require(!app.answerConsent(questions.front(), ConsentTerm::ThisTime) && !app.clients()[0].grant &&
            app.proposals().empty() &&
            call(second, describe).contains("result"),
            "revocation prevents stale disclosure approval and leaves the other session usable");
    const auto refusals = app.recentRefusals();
    require(!refusals.empty() && refusals.back().kind == "refused" &&
            refusals.back().code == errc::NotGranted, "the owner can see the recent refusal");
    require(!app.setGrant(firstId, Tier::Apply) && app.setGrant(firstId, Tier::Observe) &&
            call(first, describe).at("result").at("tier") == "observe",
            "the owner can grant within the app's allowed tier");
    require(call(first, read).at("error").at("code") == errc::ConsentRequired,
            "restoring the grant does not restore the revoked disclosure");

    require(app.disconnect(firstId), "the owner disconnects a selected client");
    std::string closedFrame;
    require(first.read(closedFrame) == httplib::ws::Fail && call(second, describe).contains("result"),
            "disconnect closes one socket and keeps the other alive");

    if (!app.rotateToken(error)) throw std::runtime_error("rotate Clients test token: " + error);
    const auto rotated = app.session();
    discovery = readSessionDiscovery();
    require(rotated && discovery && rotated->token != initial->token && discovery->token == rotated->token &&
            discovery->port == rotated->port && app.clients().empty(),
            "rotation closes all sessions and replaces the owner-only discovery file");
    Client expired(rpcUrl(rotated->port));
    require(!connect(expired, initial->token), "the old token cannot pair after rotation");
    Client fresh(rpcUrl(rotated->port));
    require(connect(fresh, rotated->token) && call(fresh, describe).contains("result"),
            "the replacement token pairs a new client");
    require(!app.revoke(connected[1].id) && app.clients().size() == 1 &&
            app.clients()[0].id != connected[1].id && call(fresh, describe).contains("result"),
            "a selected row from before rotation cannot control a new session");
    app.stop();
    require(!readSessionDiscovery(), "disabling the listener removes the owner-only discovery file");
}

void testAppControl(const std::filesystem::path& executable) {
    test::TempDirectory temp("app_control", "live");
    useTestHome(temp.path() / "home");
    std::string error;
    auto document = ui::ProjectDocument::open(temp.path() / "Private project title.adi", true, {}, error);
    if (!document) throw std::runtime_error("open test document: " + error);
    OpRequest create;
    create.opType = "track.create";
    create.payload = {{"id", 101}, {"kind", "audio"}, {"name", "Private session track"}, {"index", 0}};
    require(document->ops().submit(std::move(create)).ok, "give the document one named track");
    const auto uuid = document->store().projectUuid();
    require(!uuid.empty(), "the document has a persisted identity");
    const auto beforeHead = OpJournal(document->store()).headSeq();
    const auto beforeGeneration = document->view().generation();

    OwnerTurns owner;
    AppControlOptions options;
    options.tier = Tier::Apply;
    AppControl app([&owner](Task task) { owner.post(std::move(task)); }, std::move(options));
    app.attach(document.get());
    ui::PluginScan scan;
    scan.listed = 1;
    scan.listing.plugins.push_back({"clap", "fixture.eq", "Catalogue Fixture EQ", "Fixture Vendor", "1.0",
                                    "/private/fixture.clap", ui::PluginEntry::Kind::Effect});
    const std::vector<preset::Entry> presets = {{preset::deviceKey({"clap", "fixture.eq", std::nullopt}),
                                                "Catalogue Fixture Preset", "/private/fixture.adipreset"}};
    app.setCataloguePlugins(scan);
    app.setCataloguePresets(presets);
    if (!app.start(error)) throw std::runtime_error("start app control: " + error);
    const auto session = app.session();
    require(session.has_value() && session->port != 0 && !session->token.empty(), "the running app offers pairing");
    Client client("ws://127.0.0.1:" + std::to_string(session->port) + "/mcp");
    client.set_bearer_token_auth(session->token);
    client.set_connection_timeout(2s);
    client.set_read_timeout(3s);
    require(owner.roundTrip([&] { return static_cast<bool>(client.connect()); }), "pair over real loopback");
    const auto call = [&](const Json& frame) { return owner.roundTrip([&] { return exchange(client, frame); }); };
    call(request(1, "initialize", {{"protocolVersion", "2025-11-25"}}));
    require(call(request(2, "resources/list", Json::object())).dump().find("Private project title") ==
                std::string::npos, "listing resources exposes no project content before consent");
    require(call(request(22, "resources/list", Json::object())).dump().find("adi://browser/catalog") !=
                std::string::npos, "MCP lists the live Browser catalogue resource");

    const Json search = {{"project", uuid}, {"query", "catalogue fixture"}};
    const auto unapproved = call(callTool(23, "browser_catalog", search, "catalogue"));
    require(needsConsent(unapproved) && unapproved.dump().find("Fixture EQ") == std::string::npos,
            "the external client needs consent before receiving any catalogue row");
    approveDisclosure(app, uuid, ConsentData::BrowserCatalogue);
    const auto catalogue = call(callTool(24, "browser_catalog", search, "catalogue")).at("structuredContent");
    require(catalogue.at("total") == 2 && catalogue.at("entries")[0].at("name") == "Catalogue Fixture EQ" &&
            catalogue.at("entries")[1].at("name") == "Catalogue Fixture Preset" &&
            catalogue.dump().find("/private/") == std::string::npos,
            "the approved search returns the shared plug-in and preset without their paths");
    require(needsConsent(call(callTool(25, "browser_catalog", search, "catalogue"))),
            "a second catalogue disclosure needs its own approval");
    require(app.takeConsentQuestions().size() == 1, "the second consent question can be dismissed");

    const Json read = {{"project", uuid}};
    require(needsConsent(call(callTool(3, "project_read", read, "read"))), "the external client must ask before reading");
    approveDisclosure(app, uuid, ConsentData::TrackNames);
    const auto projection = call(callTool(4, "project_read", read, "read")).at("structuredContent");
    require(projection.at("tracks").dump().find("Private session track") != std::string::npos,
            "the approved retry sees the committed track");

    Json args = {{"project", uuid}, {"baseHead", projection.at("head")}, {"request", "Rename the track"},
                 {"ops", Json::array({{{"op", "track.rename"}, {"payload", {{"id", 101}, {"name", "Renamed"}}}}})}};
    require(needsConsent(call(callTool(5, "changeset_propose", args, "rename"))),
            "disclosing a preview asks separately");
    require(app.proposals().empty(), "the refused preview did not queue an edit");
    approveDisclosure(app, uuid, ConsentData::ChangesetPreview);
    const auto proposal = call(callTool(6, "changeset_propose", args, "rename")).at("structuredContent");
    require(proposal.at("status") == "awaiting_review" && app.proposals().size() == 1,
            "the approved preview is queued for local review");
    require(document->view().generation() == beforeGeneration && OpJournal(document->store()).headSeq() == beforeHead,
            "queuing a remote edit leaves the document alone");

    const auto applied = app.review(proposal.at("id").get<std::string>(), true);
    require(applied.ok && applied.seqs.size() == 1 && app.proposals().empty(), "local review commits one transaction");
    require(document->view().generation() > beforeGeneration &&
            document->view().committed()->findTrack(101)->name == "Renamed", "the open document's view refreshed");

    const auto currentHead = OpJournal(document->store()).headSeq();
    require(currentHead.has_value(), "the approved change has a committed head");
    args["baseHead"] = *currentHead;
    args["ops"][0]["payload"]["name"] = "Rejected by Stop Agent";
    require(needsConsent(call(callTool(7, "changeset_propose", args, "old"))),
            "ask before disclosing a proposal that will be stopped");
    approveDisclosure(app, uuid, ConsentData::ChangesetPreview);
    const auto oldProposal = call(callTool(8, "changeset_propose", args, "old")).at("structuredContent");
    const auto oldId = oldProposal.at("id").get<std::string>();
    require(oldProposal.at("status") == "awaiting_review" && app.proposals().size() == 1,
            "Stop Agent has a proposal waiting for review");

    args["ops"][0]["payload"]["name"] = "Pending before Stop";
    const auto interruptedFrame = callTool(9, "changeset_propose", args, "interrupted");
    auto interrupted = std::async(std::launch::async, [&] { return exchange(client, interruptedFrame); });
    auto interruptedTurn = owner.takeFor(3s);
    require(static_cast<bool>(interruptedTurn), "the second proposal is already waiting on the owner thread");
    const auto stopped = app.stopAgent("test surface");
    require(app.agentStopped() && stopped.rejectedProposals == 1 && app.proposals().empty(),
            "Stop Agent rejects the proposal that was awaiting review");
    const auto log = app.agentHistory(uuid);
    require(log && log->size() == 5, "the project log has one entry for each proposal, outcome and Stop press");
    const auto& first = log->at(0).event;
    const auto& accepted = log->at(1).event;
    const auto& rejected = log->at(3).event;
    const auto& press = log->at(4).event;
    require(first.kind == AgentLogKind::Proposal && first.id == proposal.at("id").get_ref<const std::string&>() &&
            first.state == "awaiting_review" && accepted.kind == AgentLogKind::ProposalOutcome &&
            accepted.id == first.id && accepted.state == "applied" && accepted.actor == "user",
            "a proposal and its explicit Apply are recorded in order");
    require(rejected.kind == AgentLogKind::ProposalOutcome && rejected.id == oldId &&
            rejected.state == "rejected" && press.kind == AgentLogKind::StopPress &&
            press.actor == "user" && press.source == "test surface" &&
            Json::parse(press.text).at("rejectedProposals") == Json::array({oldId}),
            "the Stop press records its surface and the proposal it rejected");
    app.rearmAgent();
    require(!app.agentStopped() && !app.review(oldId, true).ok,
            "re-arming cannot make the rejected proposal reviewable");
    interruptedTurn();
    require(toolError(interrupted.get()) == errc::AgentStopped && app.takeConsentQuestions().empty(),
            "an owner turn queued before Stop is refused even after re-arming");
    require(OpJournal(document->store()).headSeq() == currentHead,
            "stopping the agent and refusing its in-flight edit write nothing");

    (void)app.stopAgent("test surface");
    const Json statusArgs = {{"id", oldId}};
    require(needsConsent(call(callTool(10, "changeset_status", statusArgs, "stopped status"))),
            "the stopped agent can ask to read its proposal status");
    approveDisclosure(app, uuid, ConsentData::ChangesetPreview);
    require(call(callTool(11, "changeset_status", statusArgs, "stopped status"))
                .at("structuredContent").at("status") == "rejected",
            "the stopped agent can read the recorded rejection");
    require(needsConsent(call(callTool(12, "project_read", read, "stopped read"))),
            "the stopped agent can ask to read the project");
    approveDisclosure(app, uuid, ConsentData::TrackNames);
    require(call(callTool(13, "project_read", read, "stopped read"))
                .at("structuredContent").at("head") == *currentHead,
            "project reads still work while stopped");
    require(toolError(call(callTool(14, "changeset_propose", args, "while stopped"))) == errc::AgentStopped &&
            app.takeConsentQuestions().empty() && app.proposals().empty(),
            "new agent writes are also refused while stopped");

    const auto copyPath = temp.path() / "Copy with the same identity.adi";
    require(document->store().saveCopy(copyPath, StoreFileCollision::Fail, StoreCopyPolicy::preserve).ok,
            "copy the file with its original project UUID");
    std::string copyError;
    auto copy = ui::ProjectDocument::open(copyPath, false, {}, copyError);
    if (!copy) throw std::runtime_error("open preserved copy: " + copyError);
    require(copy->store().projectUuid() == uuid, "the preserved copy retains the UUID");
    OpRequest copyEdit;
    copyEdit.opType = "track.rename";
    copyEdit.payload = {{"id", 101}, {"name", "Independent copy"}};
    require(copy->ops().submit(std::move(copyEdit)).ok, "give the preserved copy a different edit");

    app.rearmAgent();
    args["ops"][0]["payload"]["name"] = "Fresh after rearm";
    require(needsConsent(call(callTool(15, "changeset_propose", args, "fresh"))),
            "a fresh request proceeds to the consent gate after re-arming");
    approveDisclosure(app, uuid, ConsentData::ChangesetPreview);
    const auto fresh = call(callTool(16, "changeset_propose", args, "fresh")).at("structuredContent");
    require(fresh.at("status") == "awaiting_review" && app.review(fresh.at("id").get<std::string>(), true).ok &&
            document->view().committed()->findTrack(101)->name == "Fresh after rearm",
            "a fresh proposal can be applied after re-arming");

    const auto beforeShutdown = OpJournal(document->store()).headSeq();
    require(beforeShutdown.has_value(), "the fresh change moved the committed head");
    require(OpJournal(copy->store()).headSeq() == beforeShutdown,
            "the preserved copy can diverge and still have the same numeric head");
    args["baseHead"] = *beforeShutdown;
    args["ops"][0]["payload"]["name"] = "Original file only";
    require(needsConsent(call(callTool(31, "changeset_propose", args, "original only"))),
            "the external caller asks to preview another edit in the original");
    approveDisclosure(app, uuid, ConsentData::ChangesetPreview);
    const auto originalOnly = call(callTool(32, "changeset_propose", args, "original only")).at("structuredContent");
    const auto originalId = originalOnly.at("id").get<std::string>();

    AgentLaunch launch;
    launch.command.executable = executable;
    launch.command.arguments = {"--binding-helper"};
    launch.provider.kind = AgentProviderKind::Faux;
    launch.provider.model = "fixture-model";
    require(app.checkAgent(launch, uuid).canAnswer(), "the self-launched faux helper answers its check");
    const auto headText = dumpJson(Json(*beforeShutdown));
    auto run = std::async(std::launch::async, [&] { return app.runAgent(launch, uuid, headText); });
    auto originalTurn = owner.takeFor(3s);
    require(static_cast<bool>(originalTurn), "the helper's proposal is waiting on the owner thread");
    app.attach(copy.get());

    require(app.review(originalId, true).refusal == agent::Refusal::ReadOnly &&
            OpJournal(copy->store()).headSeq() == beforeShutdown &&
            copy->view().committed()->findTrack(101)->name == "Independent copy",
            "a proposal can never be approved against another attachment at the same UUID and head");
    require(toolError(call(callTool(33, "changeset_status", {{"id", originalId}}, "original status"))) ==
                errc::InvalidParams &&
            toolError(call(callTool(34, "changeset_propose", args, "original only"))) == errc::InvalidParams &&
            app.takeConsentQuestions().empty(),
            "status and idempotent replay cannot substitute the preserved copy");
    originalTurn();
    const auto finished = run.get();
    require(finished.reason == "completed" && finished.answer == "The original project closed" &&
            OpJournal(copy->store()).headSeq() == beforeShutdown &&
            copy->view().committed()->findTrack(101)->name == "Independent copy",
            "the parked helper cannot propose, read the project or read its catalogue against the copy");
    require(app.review(originalId, false).ok, "local review can still discard the closed attachment's proposal");
    app.attach(document.get());

    args["ops"][0]["payload"]["name"] = "Must not run";
    const auto pendingFrame = callTool(17, "changeset_propose", args, "pending");
    auto remote = std::async(std::launch::async, [&] {
        require(client.send(dumpJson(pendingFrame)), "send another proposal before stopping");
        std::string frame;
        (void)client.read(frame);
    });
    auto pending = owner.takeFor(3s);
    require(static_cast<bool>(pending), "the last proposal is waiting for its owner turn");
    const auto stopping = std::chrono::steady_clock::now();
    app.stop();
    require(std::chrono::steady_clock::now() - stopping < 4s && !app.session(),
            "stop interrupts a client waiting for its owner turn");
    remote.get();
    pending();
    require(app.takeConsentQuestions().empty() && app.proposals().empty() &&
            OpJournal(document->store()).headSeq() == beforeShutdown, "the abandoned owner task did not run");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--binding-helper") return bindingHelper();
        testClientControls();
        testAppControl(std::filesystem::absolute(argv[0]));
        std::puts("PASS -- loopback app control, Clients actions, consent, review, Stop Agent and shutdown");
        return 0;
    } catch (const std::exception& exception) {
        std::printf("FAIL -- %s\n", exception.what());
        return 1;
    }
}
