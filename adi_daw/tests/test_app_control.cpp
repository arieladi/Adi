// SPDX-License-Identifier: AGPL-3.0-or-later

#include "adi/control/agent_runtime.hpp"
#include "adi/control/consent_file.hpp"
#include "adi/control/jsonrpc.hpp"
#include "adi/control/mcp.hpp"
#include "adi/device_presets.hpp"
#include "adi/ui/plugin_scan.hpp"
#include "adi/ui/project_document.hpp"
#include "adi/control/live_project.hpp"
#include "juce/app_control.hpp"
#include "juce/builtin_host.hpp"
#include "temp_directory.hpp"

#include <SQLiteCpp/Database.h>

#ifndef CPPHTTPLIB_WEBSOCKET_MAX_PAYLOAD_LENGTH
#define CPPHTTPLIB_WEBSOCKET_MAX_PAYLOAD_LENGTH 245760
#endif
#ifndef CPPHTTPLIB_WEBSOCKET_CLOSE_TIMEOUT_SECOND
#define CPPHTTPLIB_WEBSOCKET_CLOSE_TIMEOUT_SECOND 1
#endif
#include <httplib.h>
#include <sqlite3.h>

#include <algorithm>
#include <atomic>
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
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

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
        // Wake on either end of the round trip. The socket can produce a
        // reply without posting an owner task (including an error reply).
        std::packaged_task<std::invoke_result_t<Call>()> request(std::move(call));
        auto answer = request.get_future();
        bool finished = false;
        std::jthread worker([&] {
            request(); // transfers exceptions to the future as well
            {
                std::lock_guard lock(mutex_);
                finished = true;
            }
            changed_.notify_one();
        });
        const auto until = std::chrono::steady_clock::now() + 120s;
        std::unique_lock lock(mutex_);
        while (!finished) {
            if (!changed_.wait_until(lock, until, [&] { return finished || !tasks_.empty(); }))
                throw std::runtime_error("timed out waiting for an owner task or WebSocket completion");
            if (finished) break;
            Task task = std::move(tasks_.front());
            tasks_.pop_front();
            lock.unlock();
            task();
            lock.lock();
        }
        lock.unlock();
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

Json receiveReply(Client& client, const Json& requestFrame) {
    std::string frame;
    if (client.read(frame) != httplib::ws::Text)
        throw std::runtime_error("receive its WebSocket reply for request " + requestFrame.at("id").dump());
    auto reply = Json::parse(frame);
    require(reply.at("id") == requestFrame.at("id"), "the reply matches the request id");
    if (reply.contains("error"))
        throw std::runtime_error("request " + dumpJson(reply.at("id")) + " returned RPC error " +
                                 dumpJson(reply.at("error").at("code")));
    return reply.at("result");
}

Json exchange(Client& client, const Json& requestFrame) {
    require(client.send(dumpJson(requestFrame)), "send a WebSocket request");
    return receiveReply(client, requestFrame);
}

int toolError(const Json& reply) {
    return reply.value("isError", false)
        ? reply.at("structuredContent").at("error").at("code").get<int>() : 0;
}

bool needsConsent(const Json& reply) {
    return toolError(reply) == errc::ConsentRequired;
}

std::vector<ConsentItem> approveDisclosure(AppControl& app, const std::string& uuid, ConsentData wanted) {
    auto questions = app.takeConsentQuestions();
    require(questions.size() == 1, "one consent question reached the owner");
    const auto& question = questions.front();
    require(question.projectUuid == uuid && question.destination.externalMcp &&
            question.capability == ConsentCapability::ProjectRead, "consent is bound to this project and external client");
    require(std::any_of(question.data.begin(), question.data.end(), [wanted](const ConsentItem& item) {
        return item.kind == wanted && item.bytes > 0;
    }), "the consent question lists the expected kind and size");
    require(app.answerConsent(question, ConsentTerm::ThisTime), "the owner approves the disclosure once");
    return question.data;
}

std::size_t disclosed(const std::vector<ConsentItem>& items, ConsentData kind) {
    std::size_t bytes = 0;
    for (const auto& item : items)
        if (item.kind == kind) bytes += item.bytes;
    return bytes;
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

int slowApplyHelper() {
    const auto start = helperReceive();
    if (!start.is_object()) return 2;
    const auto id = start.value("id", std::string{});
    if (start.value("type", std::string{}) == "check") {
        helperSend({{"type", "ready"}, {"id", id}, {"ok", true}});
        return 0;
    }
    if (start.value("type", std::string{}) != "run") return 3;
    const auto head = Json::parse(start.at("request").get_ref<const std::string&>(), nullptr, false);
    const Json edit = {{"baseHead", head}, {"request", "Apply while slow on owner"},
                       {"ops", Json::array({{{"op", "track.rename"},
                                             {"payload", {{"id", 101}, {"name", "Applied once"}}}}})}};
    helperSend({{"type", "tool"}, {"id", id}, {"call", "slow-apply"},
                {"name", "changeset_propose"}, {"args", edit}});
    const auto reply = helperReceive();
    if (!reply.is_object() || reply.value("call", std::string{}) != "slow-apply") {
        helperSend({{"type", "ended"}, {"id", id}, {"reason", "bad_reply"}});
        return 0;
    }
    if (reply.contains("error")) {
        const int code = reply.at("error").value("code", 0);
        helperSend({{"type", "ended"}, {"id", id},
                    {"reason", code == errc::DeadlinePassed ? "deadline_passed" : "other_error"}});
        return 0;
    }
    const auto status = reply.at("result").value("status", std::string{});
    helperSend({{"type", "answer"}, {"id", id}, {"text", status}});
    helperSend({{"type", "ended"}, {"id", id}, {"reason", "completed"}});
    return 0;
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
    // The lead's answer of 29 December: the agent's view reports the arm the Arm button shows as its own
    // item. Track 102 is stored armed, and its Arm button was clicked off, as the button does it (the
    // switch is kept beside the song, with no Undo step).
    for (auto [type, payload] : std::vector<std::pair<const char*, Payload>>{
             {"track.create", {{"id", 102}, {"kind", "audio"}, {"name", "Stored arm"}, {"index", 1}}},
             {"track.setArm", {{"id", 102}, {"armed", true}}},
             {"session.setTrackArm", {{"id", 102}, {"armed", false}}}}) {
        OpRequest edit;
        edit.opType = type;
        edit.payload = std::move(payload);
        require(document->ops().submit(std::move(edit)).ok && document->synchronise(), (std::string("submit ") + type).c_str());
    }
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
    client.set_connection_timeout(30s);
    client.set_read_timeout(90s);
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
    const auto trackRow = [](const Json& view, std::int64_t id) {
        for (const auto& row : view.at("tracks"))
            if (row.at("id") == id) return row;
        return Json();
    };
    require(trackRow(projection, 101).value("armed", true) == false && trackRow(projection, 101).value("armShown", true) == false &&
            trackRow(projection, 102).value("armed", false) == true && trackRow(projection, 102).value("armShown", true) == false,
            ("29 December: the agent sees the stored arm and, as its own item, the arm the button shows: " +
             trackRow(projection, 102).dump()).c_str());
    // Auto-arm arms the selected track through the call the window makes (ui_main.cpp); the window's tick
    // hands the arm on. The song stores nothing for it.
    require(document->session().setSelectionArmedTrack(101) && document->recordStates().at(101).armed,
            "Auto-arm arms the selected track");
    app.tick(document.get());
    require(needsConsent(call(callTool(26, "project_read", read, "read"))), "the next read asks again");
    const auto armedItems = approveDisclosure(app, uuid, ConsentData::TrackNames);
    const auto armedView = call(callTool(27, "project_read", read, "read")).at("structuredContent");
    // Every item of a track row is counted in the disclosure the owner approved, armShown included.
    std::size_t trackBytes = 0;
    for (const auto& row : armedView.at("tracks"))
        for (const auto& item : row)
            if (!item.empty()) trackBytes += dumpJson(item).size();
    std::size_t topBytes = 0;
    for (const char* key : {"params", "pluginRefs"})
        if (const auto value = armedView.find(key); value != armedView.end() && !value->empty())
            topBytes += dumpJson(*value).size();
    require(disclosed(armedItems, ConsentData::TrackNames) + disclosed(armedItems, ConsentData::Devices) +
                    disclosed(armedItems, ConsentData::Parameters) ==
                trackBytes + topBytes,
            "the consent question counts every item of each track row, armShown too");
    require(trackRow(armedView, 101).value("armed", true) == false && trackRow(armedView, 101).value("armShown", false) == true &&
            trackRow(armedView, 102).value("armShown", true) == false,
            ("29 December: with Auto-arm, the agent sees the arm the button shows on the selected track, while the "
             "stored arm stays off: " + trackRow(armedView, 101).dump()).c_str());
    require(document->session().setSelectionArmedTrack(0), "Auto-arm's arm cleared again");
    app.tick(document.get());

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
    // This test holds the owner turn that produces the reply. Start the socket
    // read only after releasing that turn, outside the Stop and history checks.
    require(client.send(dumpJson(interruptedFrame)), "send the proposal to interrupt");
    auto interruptedTurn = owner.takeFor(90s);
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
    require(toolError(receiveReply(client, interruptedFrame)) == errc::AgentStopped && app.takeConsentQuestions().empty(),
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
    auto originalTurn = owner.takeFor(30s);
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
    auto pending = owner.takeFor(90s);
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

void configureLocalConnection(Client& client) {
    // The listener binds only IPv4. Use the same family even when the
    // local host name resolves to IPv6 first.
    client.set_address_family(AF_INET);
    client.set_connection_timeout(2s);
}

void testLiveDragAndSyncGuard() {
    test::TempDirectory temp("app_control", "drag_sync");
    useTestHome(temp.path() / "home");
    std::string error;
    auto document = ui::ProjectDocument::open(temp.path() / "Drag guard.adi", true, device::withBuiltinDevices(), error);
    if (!document) throw std::runtime_error("open drag guard document: " + error);
    OpRequest create;
    create.opType = "track.create";
    create.payload = {{"id", 101}, {"kind", "audio"}, {"name", "Vocals"}, {"index", 0}};
    require(document->ops().submit(std::move(create)).ok, "create track for drag guard");
    require(document->synchronise(), "realise initial session");
    const auto uuid = document->store().projectUuid();
    const auto initialHead = OpJournal(document->store()).headSeq();
    require(initialHead.has_value(), "initial track commit has a head");

    OwnerTurns owner;
    AppControlOptions options;
    options.tier = Tier::Propose;
    AppControl app([&owner](Task task) { owner.post(std::move(task)); }, std::move(options));
    app.attach(document.get());
    if (!app.start(error)) throw std::runtime_error("start drag guard app control: " + error);
    const auto session = app.session();
    require(session.has_value(), "drag guard listener started");
    Client client("ws://localhost:" + std::to_string(session->port) + "/mcp");
    client.set_bearer_token_auth(session->token);
    configureLocalConnection(client);
    client.set_read_timeout(3s);
    require(owner.roundTrip([&] { return static_cast<bool>(client.connect()); }), "connect drag guard client");
    const auto call = [&](const Json& frame) { return owner.roundTrip([&] { return exchange(client, frame); }); };
    call(request(1, "initialize", {{"protocolVersion", "2025-11-25"}}));

    const Json faderEdit = {
        {"project", uuid}, {"baseHead", *initialHead}, {"request", "Lower vocals to -12 dB"},
        {"ops", Json::array({{{"op", "mixer.setVolume"}, {"payload", {{"id", 101}, {"db", -12.0}}}}})}};
    require(needsConsent(call(callTool(2, "changeset_propose", faderEdit, "drag-vol"))),
            "ask before disclosing volume proposal");
    approveDisclosure(app, uuid, ConsentData::ChangesetPreview);
    const auto queued = call(callTool(3, "changeset_propose", faderEdit, "drag-vol")).at("structuredContent");
    const auto proposalId = queued.at("id").get<std::string>();

    const gesture::RelativeScalarSelection fader{gesture::ScalarKind::TrackVolume, 101, {}, {-70, 6, -150}};
    require(document->beginMixerDrag(fader, -6.0, "Change Track Volume"), "begin musician fader drag");
    const auto duringDrag = app.review(proposalId, true);
    require(!duringDrag.ok && duringDrag.refusal == agent::Refusal::ReadOnly &&
            OpJournal(document->store()).headSeq() == initialHead &&
            document->view().current()->findTrack(101)->volumeDb == -6.0,
            "live changeset apply is refused while a mixer drag is active without disturbing the preview");
    require(document->endMixerDrag(), "finish musician fader drag");
    require(document->view().committed()->findTrack(101)->volumeDb == -6.0,
            "musician fader release commits at -6 dB without double-shift");

    const auto afterDragHead = OpJournal(document->store()).headSeq();
    require(afterDragHead.has_value() && afterDragHead != initialHead, "drag commit advanced head");
    const Json renameEdit = {
        {"project", uuid}, {"baseHead", *afterDragHead}, {"request", "Rename vocals after drag"},
        {"ops", Json::array({{{"op", "track.rename"}, {"payload", {{"id", 101}, {"name", "Lead Vox"}}}}})}};
    require(needsConsent(call(callTool(4, "changeset_propose", renameEdit, "after-drag"))),
            "ask before disclosing post-drag rename");
    approveDisclosure(app, uuid, ConsentData::ChangesetPreview);
    const auto postDrag = call(callTool(5, "changeset_propose", renameEdit, "after-drag")).at("structuredContent");
    const auto postDragId = postDrag.at("id").get<std::string>();

    document->prepare(48000.0, 256);
    document->setAutomationArmed(true);
    require(document->startRecording(0, 0, true), "begin active recording");
    const auto duringRecord = app.review(postDragId, true);
    require(!duringRecord.ok && duringRecord.refusal == agent::Refusal::ReadOnly &&
            OpJournal(document->store()).headSeq() == afterDragHead &&
            document->view().committed()->findTrack(101)->name == "Vocals",
            "live changeset apply is refused while recording is active");
    document->stopRecording();
    document->release();

    const auto realisedBefore = document->session().realisedAppliedSequence();
    const auto applied = app.review(postDragId, true);
    require(applied.ok && document->view().committed()->findTrack(101)->name == "Lead Vox" &&
            document->session().realisedAppliedSequence() != realisedBefore,
            "approved edit after drag and recording succeeds and immediately synchronises the live session");

    // SC-684: during playback, LiveProject refuses deleting a child under a
    // frozen ancestor group or moving one through track.setParent.companions.
    const auto createTrack = [&](std::int64_t id, const char* kind, const char* name, int index,
                                 std::int64_t parent = 0) {
        OpRequest req;
        req.opType = "track.create";
        req.payload = {{"id", id}, {"kind", kind}, {"name", name}, {"index", index}};
        if (parent != 0) req.payload["parent"] = parent;
        require(document->ops().submit(std::move(req)).ok, "seed track for frozen lineage guard");
    };
    createTrack(102, "group", "Frozen Bus", 1);
    createTrack(103, "audio", "Bus Child", 0, 102);
    createTrack(104, "audio", "Unrelated", 2);
    createTrack(105, "group", "Nested", 1, 102);
    document->store().db().exec(
        "INSERT INTO media_files(id,hash_blake3,orig_name,sample_rate,channels,frames,format,embedded) "
        "VALUES (901,'0000000000000000000000000000000000000000000000000000000000000000',"
        "'freeze.wav',48000,2,48000,'wav',0)");
    document->store().db().exec(
        "INSERT INTO frozen_renders(track_id,pre_media_id,post_media_id,frames,sample_rate,channels,"
        "fingerprint,identities,original_armed) "
        "VALUES (102,901,901,48000,48000,2,'0000000000000000000000000000000000000000000000000000000000000000',X'',0)");
    auto live = LiveProject::open(*document, error);
    if (!live) throw std::runtime_error("open live project for frozen lineage guard: " + error);
    document->prepare(48000.0, 256);
    require(document->mailbox().post(ui::TransportMailbox::Command::Play), "request playback for frozen guard");
    require(document->mailbox().desiredPlaying(), "playback requested before testing frozen tracks");

    const auto frozenHead = OpJournal(document->store()).headSeq();
    auto deleteChild = agent::begin(document->store(), "Delete child of frozen group", "test", 0);
    {
        OpRequest del;
        del.opType = "track.delete";
        del.payload = {{"id", 103}};
        deleteChild.ops.push_back(std::move(del));
    }
    const auto delResult = live->applyChangeset(deleteChild, {});
    require(!delResult.ok && delResult.refusal == agent::Refusal::ReadOnly &&
            delResult.error == "Stop playback first." &&
            OpJournal(document->store()).headSeq() == frozenHead,
            "deleting a child under a frozen ancestor group is refused during playback");

    auto companionMove = agent::begin(document->store(), "Move companion out of frozen group", "test", 0);
    {
        OpRequest move;
        move.opType = "track.setParent";
        move.payload = {{"id", 104},
                        {"parent", nullptr},
                        {"companions", Json::array({{{"id", 103}, {"parent", nullptr}}})}};
        companionMove.ops.push_back(std::move(move));
    }
    const auto compResult = live->applyChangeset(companionMove, {});
    require(!compResult.ok && compResult.refusal == agent::Refusal::ReadOnly &&
            compResult.error == "Stop playback first." &&
            OpJournal(document->store()).headSeq() == frozenHead,
            "track.setParent companions touching a frozen lineage are refused during playback");

    const auto checkFrozenEdit = [&](const char* type, Payload payload, const char* message) {
        auto edit = agent::begin(document->store(), message, "test", 0);
        OpRequest requestOp;
        requestOp.opType = type;
        requestOp.payload = std::move(payload);
        edit.ops.push_back(std::move(requestOp));
        const auto result = live->applyChangeset(edit, {});
        require(!result.ok && result.refusal == agent::Refusal::ReadOnly &&
                result.error == "Stop playback first." &&
                OpJournal(document->store()).headSeq() == frozenHead, message);
    };
    checkFrozenEdit("track.create",
                    {{"id", 106}, {"kind", "audio"}, {"parent", 105}, {"index", 0}},
                    "creating a track under a frozen ancestor is refused during playback");
    checkFrozenEdit("arranger.splice",
                    {{"id", 0}, {"changes", Json::array({
                        {{"table", "frozen_groups"}, {"id", 102},
                         {"before", {{"track_id", 102}, {"members", "[]"}}}, {"after", nullptr}}
                    })}},
                    "editing a frozen group scope is refused during playback");

    require(document->mailbox().post(ui::TransportMailbox::Command::Stop), "stop playback after frozen guard");
    document->release();
    document->store().db().exec("DELETE FROM frozen_renders WHERE track_id = 102");
    require(document->synchronise(), "resynchronise after clearing frozen fixture");

    // A device inserted in the same batch has no live key input yet.
    document->store().db().exec("INSERT INTO plugin_refs(id,format,uid,name) "
                                "VALUES(910,'internal','org.adidaw.builtin.compressor','Compressor')");
    document->prepare(48000., 256);
    auto keyEdit = agent::begin(document->store(), "Add keyed compressor", "test", 0);
    const auto append = [&](const char* type, Payload payload) {
        OpRequest op;
        op.opType = type;
        op.payload = std::move(payload);
        keyEdit.ops.push_back(std::move(op));
    };
    append("chain.create", {{"id", 910}, {"track", 104}, {"ord", 0}, {"name", "Devices"}});
    append("device.insert", {{"id", 910}, {"chain", 910}, {"ord", 0}, {"ref", 910},
                             {"name", "Compressor"}, {"latency", 0}});
    append("routing.connect", {{"id", 909}, {"srcKind", "track"}, {"src", 101},
                               {"dstKind", "device"}, {"dst", 910}, {"kind", "sidechain"}});
    const auto keyPreview = live->preview(keyEdit, {});
    if (!keyPreview.ok) throw std::runtime_error("new sidechain preview: " + keyPreview.error);
    const auto inserted = live->applyChangeset(keyEdit, {});
    if (!inserted.ok) throw std::runtime_error("new sidechain apply: " + inserted.error);
    require(document->synchronise() && document->session().instanceFor(910) != nullptr,
            "an inserted device accepts a sidechain in the same edit");
    const auto requestsBefore = document->store().db().execAndGet("SELECT count(*) FROM agent_requests").getInt64();

    // SC-800/SC-804 parity: LiveProject must refuse routing loops before
    // committing so the running session never desynchronises from the store.
    const auto beforeLoop = OpJournal(document->store()).headSeq();
    auto loopEdit = agent::begin(document->store(), "Create audio routing loop", "test", 0);
    {
        OpRequest a;
        a.opType = "routing.connect";
        a.payload = {{"id", 910}, {"srcKind", "track"}, {"src", 101},
                     {"dstKind", "track"}, {"dst", 104}, {"kind", "main"}};
        OpRequest b;
        b.opType = "routing.connect";
        b.payload = {{"id", 911}, {"srcKind", "track"}, {"src", 104},
                     {"dstKind", "track"}, {"dst", 101}, {"kind", "main"}};
        loopEdit.ops.push_back(std::move(a));
        loopEdit.ops.push_back(std::move(b));
    }
    const auto loopPreview = live->preview(loopEdit, {});
    const auto loopResult = live->applyChangeset(loopEdit, {});
    const bool caughtUp = document->synchronise();
    if (loopResult.ok)
        throw std::runtime_error(caughtUp ? "audio cycle was committed" : "audio cycle was committed and playback failed to refresh");
    require(!loopResult.ok && loopResult.refusal == agent::Refusal::Invalid &&
            loopResult.error.find("routing loop") != std::string::npos &&
            !loopPreview.ok && loopPreview.refusal == agent::Refusal::Invalid &&
            OpJournal(document->store()).headSeq() == beforeLoop && caughtUp &&
            document->store().db().execAndGet("SELECT count(*) FROM agent_requests").getInt64() == requestsBefore,
            "live changeset apply refuses an Audio To loop without desynchronising the session");
    app.stop();
}

void testAgentToolTimeoutAfterTaken(const std::filesystem::path& executable) {
    test::TempDirectory temp("app_control", "agent_timeout");
    useTestHome(temp.path() / "home");
    std::string error;
    auto document = ui::ProjectDocument::open(temp.path() / "Slow apply.adi", true, {}, error);
    if (!document) throw std::runtime_error("open slow apply document: " + error);
    OpRequest create;
    create.opType = "track.create";
    create.payload = {{"id", 101}, {"kind", "audio"}, {"name", "Original"}, {"index", 0}};
    require(document->ops().submit(std::move(create)).ok, "create track for timeout test");
    const auto uuid = document->store().projectUuid();
    const auto headBefore = OpJournal(document->store()).headSeq();
    require(headBefore.has_value(), "slow apply fixture has a head");

    OwnerTurns owner;
    AppControlOptions options;
    options.tier = Tier::Apply;
    options.agentToolTimeout = 500ms;
    std::atomic<std::int64_t> serviceTime{1000};
    ServiceOptions timing;
    timing.nowMs = [&] { return serviceTime.load(); };
    AppControl app([&owner](Task task) { owner.post(std::move(task)); }, std::move(options), std::move(timing));
    app.attach(document.get());

    AgentLaunch launch;
    launch.command.executable = executable;
    launch.command.arguments = {"--slow-apply-helper"};
    launch.provider.kind = AgentProviderKind::Faux;
    launch.provider.model = "fixture-model";
    require(app.checkAgent(launch, uuid).canAnswer(), "slow-apply faux helper is ready");

    // 1. Owner takes the call before the timeout, then finishes committing after it.
    auto runTaken = std::async(std::launch::async, [&] {
        return app.runAgent(launch, uuid, dumpJson(Json(*headBefore)));
    });
    auto takenTurn = owner.takeFor(30s);
    require(static_cast<bool>(takenTurn), "agent proposal reached the owner queue");
    std::atomic<bool> slept{false};
    sqlite3_progress_handler(
        document->store().db().getHandle(), 1,
        [](void* arg) -> int {
            auto* flag = static_cast<std::atomic<bool>*>(arg);
            if (!flag->exchange(true)) std::this_thread::sleep_for(900ms);
            return 0;
        },
        &slept);
    takenTurn();
    sqlite3_progress_handler(document->store().db().getHandle(), 0, nullptr, nullptr);
    const auto takenResult = runTaken.get();
    const auto headAfter = OpJournal(document->store()).headSeq();
    require(slept.load() && takenResult.reason == "completed" && takenResult.answer == "applied" &&
            headAfter != headBefore && document->view().committed()->findTrack(101)->name == "Applied once",
            "an already-taken agent tool call waits for its real outcome instead of returning DeadlinePassed");

    // 2. Owner never takes the call before the timeout: abandon wins and late turn skips.
    auto runAbandoned = std::async(std::launch::async, [&] {
        return app.runAgent(launch, uuid, dumpJson(Json(*headAfter)));
    });
    auto abandonedTurn = owner.takeFor(30s);
    require(static_cast<bool>(abandonedTurn), "second proposal queued on owner");
    const auto abandonedResult = runAbandoned.get();
    abandonedTurn();
    require(abandonedResult.reason == "deadline_passed" &&
            OpJournal(document->store()).headSeq() == headAfter,
            "an untaken agent tool call is abandoned cleanly on timeout without committing late");

    // 3. A configured timeout above Service's 10 s default keeps the call
    // alive until the owner takes it within agentToolTimeout.
    AppControlOptions extended;
    extended.tier = Tier::Apply;
    extended.agentToolTimeout = 15s;
    app.configure(extended);
    auto runExtended = std::async(std::launch::async, [&] {
        return app.runAgent(launch, uuid, dumpJson(Json(*headAfter)));
    });
    auto extendedTurn = owner.takeFor(30s);
    require(static_cast<bool>(extendedTurn), "extended-timeout proposal reached the owner queue");
    serviceTime.fetch_add(10200);
    extendedTurn();
    const auto extendedResult = runExtended.get();
    require(extendedResult.reason == "completed" && extendedResult.answer == "applied" &&
            OpJournal(document->store()).headSeq() != headAfter,
            "configured agentToolTimeout above 10 s is honored by Service::call's deadline");
}

void testResponseFrameLimits() {
    test::TempDirectory temp("app_control", "frame_limits");
    useTestHome(temp.path() / "home");
    std::string error;
    auto document = ui::ProjectDocument::open(temp.path() / "Large song.adi", true, {}, error);
    if (!document) throw std::runtime_error("open frame limits document: " + error);

    const auto makeOp = [](const char* type, Payload payload, const char* label) {
        OpRequest req;
        req.opType = type;
        req.payload = std::move(payload);
        req.label = label;
        return req;
    };
    std::vector<OpRequest> seed;
    seed.push_back(makeOp("track.create", {{"id", 101}, {"kind", "midi"}, {"name", "Keys"}, {"index", 0}},
                          "Create Keys"));
    seed.push_back(makeOp("track.create", {{"id", 102}, {"kind", "midi"}, {"name", "Quotes"}, {"index", 1}},
                          "Create Quotes"));
    seed.push_back(makeOp("clip.create",
                          {{"id", 201}, {"track", 101}, {"kind", "midi"}, {"name", "Dense"}, {"pos", 0}, {"length", 120000}},
                          "Create Clip"));
    for (int i = 1; i <= 1500; ++i) {
        seed.push_back(makeOp("note.insert",
                              {{"clip", 201}, {"note", static_cast<std::uint64_t>(i)}, {"start", i * 60},
                               {"dur", 30}, {"key", 60}},
                              "Add Note"));
    }
    const std::string quoteHeavy(200, '"');
    for (int c = 1; c <= 180; ++c) {
        seed.push_back(makeOp("clip.create",
                              {{"id", 300 + c}, {"track", 102}, {"kind", "midi"}, {"name", quoteHeavy},
                               {"pos", c * 960}, {"length", 480}},
                              "Add Quote Clip"));
    }
    // Remarks exceeding the 512-byte section reserve must still let level-1
    // projection truncate clips to fit one frame rather than failing OverLimit.
    const std::string remarkText(400, 'r');
    for (int r = 1; r <= 20; ++r) {
        seed.push_back(makeOp("remark.add",
                              {{"id", 400 + r}, {"kind", "track"}, {"target", 102}, {"author", "user"},
                               {"text", remarkText}, {"created", 0}},
                              "Add Track Remark"));
    }
    require(OpJournal(document->store()).commit(seed).ok, "seed dense notes, quote-heavy clips and remarks");
    const auto uuid = document->store().projectUuid();
    const auto head = OpJournal(document->store()).headSeq();
    require(head.has_value(), "seeded song has a head");

    OwnerTurns owner;
    AppControlOptions options;
    options.tier = Tier::Propose;
    AppControl app([&owner](Task task) { owner.post(std::move(task)); }, std::move(options));
    app.attach(document.get());
    if (!app.start(error)) throw std::runtime_error("start frame limits app control: " + error);
    const auto session = app.session();
    require(session.has_value(), "frame limits listener started");
    Client client("ws://localhost:" + std::to_string(session->port) + "/mcp");
    client.set_bearer_token_auth(session->token);
    configureLocalConnection(client);
    client.set_read_timeout(5s);
    require(owner.roundTrip([&] { return static_cast<bool>(client.connect()); }), "connect frame limits client");
    const auto call = [&](const Json& frame) { return owner.roundTrip([&] { return exchange(client, frame); }); };
    call(request(1, "initialize", {{"protocolVersion", "2025-11-25"}}));

    // Quote-heavy level-1 clips would overflow 240 KiB after MCP escaping if counted raw.
    const Json escapedRead = {{"project", uuid}, {"level", 1}, {"tracks", {102}}};
    require(needsConsent(call(callTool(2, "project_read", escapedRead, "escaped-read"))),
            "quote-heavy level-1 read asks consent first");
    approveDisclosure(app, uuid, ConsentData::Clips);
    const auto escapedReply = call(callTool(3, "project_read", escapedRead, "escaped-read"));
    require(toolError(escapedReply) == 0 && escapedReply.at("structuredContent").value("clipsTruncated", false) &&
            !escapedReply.at("structuredContent").at("clips").empty() &&
            escapedReply.at("structuredContent").at("remarks").size() == 20,
            "quote-heavy level-1 read with large remarks accounts for MCP escaping and fits inside one frame");

    const Json denseRead = {{"project", uuid}, {"level", 2}, {"tracks", {101}}, {"clips", {201}}};
    require(needsConsent(call(callTool(4, "project_read", denseRead, "dense-read"))),
            "dense level-2 read asks consent first");
    approveDisclosure(app, uuid, ConsentData::Notes);
    const auto denseReply = call(callTool(5, "project_read", denseRead, "dense-read"));
    require(toolError(denseReply) == 0 && denseReply.at("structuredContent").value("notesTruncated", false) &&
            !denseReply.at("structuredContent").at("notes").empty(),
            "dense level-2 read fits the loopback frame by truncating notes instead of failing OverLimit");

    Json hugeOps = Json::array();
    for (int i = 0; i < 1400; ++i)
        hugeOps.push_back({{"op", "mixer.setVolume"}, {"payload", {{"id", 101}, {"db", -1.0}}}});
    const Json hugeProposal = {
        {"project", uuid}, {"baseHead", *head}, {"request", "Too many ops for one response frame"},
        {"ops", std::move(hugeOps)}};
    const auto over = call(callTool(6, "changeset_propose", hugeProposal, "huge-proposal"));
    require(toolError(over) == errc::OverLimit && app.takeConsentQuestions().empty() && app.proposals().empty(),
            "oversized proposal refuses OverLimit before asking consent or queuing an orphan changeset");

    // Oversized project_graph refuses OverLimit before asking consent.
    std::vector<OpRequest> manyTracks;
    const std::string wideTrack(600, '"');
    for (int i = 1; i <= 100; ++i)
        manyTracks.push_back(makeOp("track.create",
                                    {{"id", 500 + i}, {"kind", "audio"}, {"name", wideTrack}, {"index", i}},
                                    "Add Wide Track"));
    require(OpJournal(document->store()).commit(manyTracks).ok, "seed quote-heavy tracks for graph limit");
    const auto graphFrame = request(7, "resources/read", {{"uri", "adi://projects/" + uuid + "/graph"}});
    const auto graphReply = owner.roundTrip([&] {
        require(client.send(dumpJson(graphFrame)), "send oversized graph resource read");
        std::string raw;
        require(client.read(raw) == httplib::ws::Text, "receive graph refusal");
        return Json::parse(raw);
    });
    require(graphReply.contains("error") && graphReply.at("error").value("code", 0) == errc::OverLimit &&
            app.takeConsentQuestions().empty(),
            "oversized project_graph refuses OverLimit before asking consent");
    app.stop();
}

void testLoopbackStandingConsentSurvivesReconnect() {
    test::TempDirectory temp("app_control", "standing_consent");
    useTestHome(temp.path() / "home");
    std::string error;
    auto document = ui::ProjectDocument::open(temp.path() / "Standing consent.adi", true, {}, error);
    if (!document) throw std::runtime_error("open standing consent document: " + error);
    OpRequest create;
    create.opType = "track.create";
    create.payload = {{"id", 101}, {"kind", "audio"}, {"name", "Bass"}, {"index", 0}};
    require(document->ops().submit(std::move(create)).ok, "create track for standing consent");
    const auto uuid = document->store().projectUuid();

    OwnerTurns owner;
    AppControlOptions options;
    options.tier = Tier::Observe;
    AppControl app([&owner](Task task) { owner.post(std::move(task)); }, std::move(options));
    app.attach(document.get());
    if (!app.start(error)) throw std::runtime_error("start standing consent app control: " + error);
    const auto session = app.session();
    require(session.has_value(), "standing consent listener started");
    const Json read = {{"project", uuid}};

    {
        Client once("ws://localhost:" + std::to_string(session->port) + "/mcp");
        once.set_bearer_token_auth(session->token);
        configureLocalConnection(once);
        once.set_read_timeout(3s);
        require(owner.roundTrip([&] { return static_cast<bool>(once.connect()); }), "connect one-time client");
        const auto call = [&](const Json& frame) { return owner.roundTrip([&] { return exchange(once, frame); }); };
        call(request(1, "initialize", {{"protocolVersion", "2025-11-25"}}));
        require(needsConsent(call(callTool(2, "project_read", read, "once"))), "approve a single read");
        approveDisclosure(app, uuid, ConsentData::TrackNames);
        once.close();
    }
    {
        Client first("ws://localhost:" + std::to_string(session->port) + "/mcp");
        first.set_bearer_token_auth(session->token);
        configureLocalConnection(first);
        first.set_read_timeout(3s);
        require(owner.roundTrip([&] { return static_cast<bool>(first.connect()); }), "connect first client");
        const auto call = [&](const Json& frame) { return owner.roundTrip([&] { return exchange(first, frame); }); };
        call(request(1, "initialize", {{"protocolVersion", "2025-11-25"}}));
        require(needsConsent(call(callTool(2, "project_read", read, "standing-1"))),
                "a reconnect cannot spend the previous connection's one-time approval");
        const auto questions = app.takeConsentQuestions();
        require(questions.size() == 1 && questions.front().destination.externalMcp,
                "external loopback MCP read asks for a separate standing grant");
        require(app.answerConsent(questions.front(), ConsentTerm::UntilRevoked),
                "approve standing consent until revoked");
        require(toolError(call(callTool(3, "project_read", read, "standing-1"))) == 0,
                "first client reads after standing approval");
        first.close();
    }
    const auto ledgerAfterFirst = adi::control::detail::readConsentFile(adi::control::detail::consentFilePath(), ConsentLedger::kMaxFileBytes);
    require(ledgerAfterFirst.has_value(), "standing grant persisted to ledger");
    const auto grantsAfterFirst = Json::parse(*ledgerAfterFirst).at("grants").size();
    require(grantsAfterFirst > 0, "standing grant stored ledger rows");

    {
        Client second("ws://localhost:" + std::to_string(session->port) + "/mcp");
        second.set_bearer_token_auth(session->token);
        configureLocalConnection(second);
        second.set_read_timeout(3s);
        require(owner.roundTrip([&] { return static_cast<bool>(second.connect()); }), "connect second client");
        const auto call = [&](const Json& frame) { return owner.roundTrip([&] { return exchange(second, frame); }); };
        call(request(1, "initialize", {{"protocolVersion", "2025-11-25"}}));
        const auto reply = call(callTool(2, "project_read", read, "standing-2"));
        require(toolError(reply) == 0 && app.takeConsentQuestions().empty() &&
                reply.at("structuredContent").at("tracks").dump().find("Bass") != std::string::npos,
                "reconnected loopback client reuses standing consent without re-prompting or leaking rows");
        second.close();
    }
    const auto ledgerAfterSecond = adi::control::detail::readConsentFile(adi::control::detail::consentFilePath(), ConsentLedger::kMaxFileBytes);
    require(ledgerAfterSecond.has_value() &&
            Json::parse(*ledgerAfterSecond).at("grants").size() == grantsAfterFirst,
            "reconnecting does not leak additional rows into the consent ledger");
    app.stop();
    const auto retired = adi::control::detail::readConsentFile(adi::control::detail::consentFilePath(),
                                                                 ConsentLedger::kMaxFileBytes);
    require(retired && Json::parse(*retired).at("grants").empty(), "stopped pairing leaves no grants");
    if (!app.start(error)) throw std::runtime_error("restart with a new pairing: " + error);
    const auto next = app.session();
    require(next.has_value(), "new listener started");
    Client fresh("ws://localhost:" + std::to_string(next->port) + "/mcp");
    fresh.set_bearer_token_auth(next->token);
    configureLocalConnection(fresh);
    fresh.set_read_timeout(3s);
    require(owner.roundTrip([&] { return static_cast<bool>(fresh.connect()); }), "connect new pairing");
    const auto freshCall = [&](const Json& frame) { return owner.roundTrip([&] { return exchange(fresh, frame); }); };
    freshCall(request(1, "initialize", {{"protocolVersion", "2025-11-25"}}));
    require(needsConsent(freshCall(callTool(2, "project_read", read, "fresh"))),
            "a new pairing does not inherit the previous pairing's standing grant");
    fresh.close();
    app.stop();
}

void testLivePolicyReconfigure() {
    test::TempDirectory temp("app_control", "reconfigure");
    useTestHome(temp.path() / "home");
    std::string error;
    auto document = ui::ProjectDocument::open(temp.path() / "Policy song.adi", true, {}, error);
    if (!document) throw std::runtime_error("open policy song: " + error);
    OpRequest create;
    create.opType = "track.create";
    create.payload = {{"id", 101}, {"kind", "audio"}, {"name", "Guitar"}, {"index", 0}};
    require(document->ops().submit(std::move(create)).ok, "create track for policy test");
    const auto uuid = document->store().projectUuid();
    const auto head = OpJournal(document->store()).headSeq();
    require(head.has_value(), "policy track commit has head");

    OwnerTurns owner;
    AppControlOptions options;
    options.tier = Tier::Observe;
    AppControl app([&owner](Task task) { owner.post(std::move(task)); }, options);
    app.attach(document.get());
    if (!app.start(error)) throw std::runtime_error("start policy app control: " + error);
    const auto beforeSession = app.session();
    require(beforeSession.has_value(), "policy listener started");

    Client client("ws://localhost:" + std::to_string(beforeSession->port) + "/mcp");
    client.set_bearer_token_auth(beforeSession->token);
    configureLocalConnection(client);
    client.set_read_timeout(3s);
    require(owner.roundTrip([&] { return static_cast<bool>(client.connect()); }), "connect policy client");
    const auto call = [&](const Json& frame) { return owner.roundTrip([&] { return exchange(client, frame); }); };
    call(request(1, "initialize", {{"protocolVersion", "2025-11-25"}}));

    const Json oneOp = {
        {"project", uuid}, {"baseHead", *head}, {"request", "One rename"},
        {"ops", Json::array({{{"op", "track.rename"}, {"payload", {{"id", 101}, {"name", "Acoustic"}}}}})}};
    require(call(request(2, "tools/list", Json::object())).dump().find("\"changeset_propose\"") == std::string::npos &&
            toolError(call(callTool(3, "changeset_propose", oneOp, "obs-1"))) == errc::NotGranted,
            "at Observe tier, connected client does not see or call changeset_propose");

    AppControlOptions proposePolicy = options;
    proposePolicy.tier = Tier::Propose;
    proposePolicy.limits.maxOps = 1;
    proposePolicy.maxOpsPerMinute = 10;
    app.configure(proposePolicy);
    const auto afterRaise = app.session();
    require(afterRaise.has_value() && afterRaise->port == beforeSession->port &&
            afterRaise->token == beforeSession->token,
            "policy-only configure preserves the active listener port and session token");
    require(call(request(4, "tools/list", Json::object())).dump().find("\"changeset_propose\"") != std::string::npos,
            "raising Observe to Propose updates connected clients' grants and tools/list live");
    const Json twoOps = {
        {"project", uuid}, {"baseHead", *head}, {"request", "Two ops past new maxOps"},
        {"ops", Json::array({{{"op", "track.rename"}, {"payload", {{"id", 101}, {"name", "A"}}}},
                             {{"op", "track.rename"}, {"payload", {{"id", 101}, {"name", "B"}}}}})}};
    require(toolError(call(callTool(5, "changeset_propose", twoOps, "cap-check"))) == errc::OverLimit,
            "updated maxOps takes effect immediately on live connections");
    require(needsConsent(call(callTool(6, "changeset_propose", oneOp, "raised-1"))),
            "live client can now reach changeset_propose without reconnecting");
    (void)app.takeConsentQuestions();

    AppControlOptions observeAgain = proposePolicy;
    observeAgain.tier = Tier::Observe;
    app.configure(observeAgain);
    require(call(request(7, "tools/list", Json::object())).dump().find("\"changeset_propose\"") == std::string::npos &&
            toolError(call(callTool(8, "changeset_propose", oneOp, "lowered-1"))) == errc::NotGranted,
            "lowering Propose back to Observe immediately revokes write tools on live connections");

    AppControlOptions listenerChange = observeAgain;
    listenerChange.allowedOrigins = {"https://example.test"};
    app.configure(listenerChange);
    require(!app.session().has_value(), "changing listener options still stops the listener for restart");

    listenerChange.writeDiscoveryFile = true;
    app.configure(listenerChange);
    require(app.syncListener(true).empty() && app.session(), "enable the listener from settings");
    AppControl competing([&owner](Task task) { owner.post(std::move(task)); }, listenerChange);
    const auto notice = competing.syncListener(true);
    require(notice.find("Control API") != std::string::npos && notice.find("discovery") != std::string::npos &&
            !competing.session(), "startup failure supplies an owner notice without exposing a session");
    require(app.syncListener(false).empty() && !app.session(), "disabling control stops the running listener");
    require(competing.syncListener(true).empty() && competing.session(),
            "startup succeeds after the first listener releases the discovery file");
    competing.stop();
}

class EditorGuardPlugin final : public device::DeviceInstance {
public:
    const device::DeviceIdentity& identity() const noexcept override { return id_; }
    bool loaded() const noexcept override { return true; }
    void process(const engine::NodeIo& io) noexcept override { device::passThrough(io); }
    std::vector<std::string> stateRoles() const override { return {"chunk"}; }
    std::vector<std::uint8_t> saveState(const std::string& role) const override {
        return role == "chunk" ? std::vector<std::uint8_t>{patch} : std::vector<std::uint8_t>{};
    }
    bool loadState(const std::string& role, const std::vector<std::uint8_t>& bytes) override {
        if (role != "chunk" || bytes.size() != 1) return false;
        patch = bytes.front();
        return true;
    }

    std::uint8_t patch = 1;

private:
    device::DeviceIdentity id_{"clap", "test.live-editor-guard", "Editor Guard Fixture", "Test", "1.0"};
};

void testLiveOpenPluginEditorGuard() {
    test::TempDirectory temp("app_control", "open_editor");
    useTestHome(temp.path() / "home");
    const auto loader = [](const engine::DeviceRequest& request, std::string&)
        -> std::unique_ptr<device::DeviceInstance> {
        return request.ref && request.ref->uid == "test.live-editor-guard"
            ? std::make_unique<EditorGuardPlugin>() : nullptr;
    };
    const auto projectPath = temp.path() / "Open editor.adi";
    std::string error;
    auto document = ui::ProjectDocument::open(projectPath, true, loader, error);
    if (!document) throw std::runtime_error("open editor guard document: " + error);
    const auto createTrack = [&](std::int64_t id, const char* kind, const char* name, int index) {
        OpRequest create;
        create.opType = "track.create";
        create.payload = {{"id", id}, {"kind", kind}, {"name", name}, {"index", index}};
        require(document->ops().submit(std::move(create)).ok, "create track for open editor guard");
    };
    createTrack(101, "audio", "Synth", 0);
    createTrack(102, "group", "Bus", 1);
    createTrack(103, "audio", "Other", 2);
    rows::PluginRef ref;
    ref.format = "clap";
    ref.uid = "test.live-editor-guard";
    ref.name = "Editor Guard Fixture";
    ref.subtype = "effect";
    require(document->insertPlugin(ref, 101) && document->capturePluginState(),
            "insert third-party plug-in and save initial state");
    const auto deviceId = document->store().db().execAndGet(
        "SELECT d.id FROM devices d JOIN device_chains c ON c.id=d.chain_id WHERE c.track_id=101").getInt64();
    const auto initialHash = document->store().db().execAndGet(
        "SELECT state_hash FROM plugin_state WHERE device_id=" + std::to_string(deviceId) +
        " AND stream_role='chunk'").getString();
    auto* plugin = dynamic_cast<EditorGuardPlugin*>(document->session().instanceFor(deviceId));
    require(plugin != nullptr && plugin->patch == 1, "plug-in instance is live at initial patch");
    plugin->patch = 7;
    require(document->capturePluginState() && !initialHash.empty() &&
            document->store().getStateBlob(initialHash).has_value(),
            "save updated baseline state while retaining an earlier state blob");

    auto live = LiveProject::open(*document, error);
    if (!live) throw std::runtime_error("open live project for editor guard: " + error);

    require(document->beginPluginEditorState(deviceId) && document->hasPluginEditorState(deviceId) &&
            !document->hasPendingParameterGestures(),
            "open plug-in editor without starting a parameter gesture");
    plugin->patch = 42;
    const auto headBefore = OpJournal(document->store()).headSeq();

    const auto tryApplyBatch = [&](const char* label,
                                   std::initializer_list<std::pair<const char*, Payload>> ops) {
        auto edit = agent::begin(document->store(), label, "test", 0);
        for (const auto& [opType, payload] : ops) {
            OpRequest op;
            op.opType = opType;
            op.payload = payload;
            edit.ops.push_back(std::move(op));
        }
        return live->applyChangeset(edit, {});
    };
    const auto tryApply = [&](const char* opType, Payload payload) {
        return tryApplyBatch(opType, {{opType, std::move(payload)}});
    };

    const auto loadRefused = tryApply("device.loadState",
        {{"dev", deviceId}, {"role", "chunk"}, {"hash", initialHash}});
    require(!loadRefused.ok && loadRefused.refusal == agent::Refusal::ReadOnly &&
            OpJournal(document->store()).headSeq() == headBefore && plugin->patch == 42,
            "overwriting state on a device with an open plug-in editor is refused without losing live edits");
    const auto removeRefused = tryApply("device.remove", {{"id", deviceId}});
    require(!removeRefused.ok && removeRefused.refusal == agent::Refusal::ReadOnly &&
            OpJournal(document->store()).headSeq() == headBefore && plugin->patch == 42,
            "removing a device with an open plug-in editor is refused without losing live edits");
    const auto trackRefused = tryApply("track.delete", {{"id", 101}});
    require(!trackRefused.ok && trackRefused.refusal == agent::Refusal::ReadOnly &&
            OpJournal(document->store()).headSeq() == headBefore && plugin->patch == 42,
            "deleting a track containing an open plug-in editor is refused without losing live edits");
    const auto reparentDeleteRefused = tryApplyBatch("reparent-delete", {
        {"track.setParent", {{"id", 101}, {"parent", 102}}},
        {"track.delete", {{"id", 102}}}});
    require(!reparentDeleteRefused.ok && reparentDeleteRefused.refusal == agent::Refusal::ReadOnly &&
            OpJournal(document->store()).headSeq() == headBefore && plugin->patch == 42,
            "reparenting a track with an open plug-in editor into a deleted group is refused");
    const auto companionDeleteRefused = tryApplyBatch("companion-delete", {
        {"track.setParent", {{"id", 103}, {"parent", 102},
                             {"companions", Json::array({{{"id", 101}, {"parent", 102}}})}}},
        {"track.delete", {{"id", 102}}}});
    require(!companionDeleteRefused.ok && companionDeleteRefused.refusal == agent::Refusal::ReadOnly &&
            OpJournal(document->store()).headSeq() == headBefore && plugin->patch == 42,
            "reparenting a companion track with an open plug-in editor into a deleted group is refused");

    const auto renameOk = tryApply("track.rename", {{"id", 101}, {"name", "Lead Synth"}});
    require(renameOk.ok && plugin->patch == 42,
            "unrelated edits still apply while a plug-in editor is open");

    require(document->endPluginEditorState(deviceId) && !document->hasPluginEditorState(deviceId),
            "closing the plug-in editor saves the live edits");
    const auto removeOk = tryApply("device.remove", {{"id", deviceId}});
    const auto* removedEntry = document->session().entryFor(deviceId);
    require(removeOk.ok && (!removedEntry || removedEntry->retired) &&
            document->store().db().execAndGet(
                "SELECT count(*) FROM devices WHERE id=" + std::to_string(deviceId)).getInt() == 0,
            "removing the device succeeds once the plug-in editor is closed");
    live->detach();
    live.reset();
    document->release();
    document.reset();

    auto reopened = ui::ProjectDocument::open(projectPath, false, loader, error);
    require(reopened && reopened->ops().undo().ok && reopened->synchronise(),
            "reopening and undoing restores the removed device");
    auto* restored = dynamic_cast<EditorGuardPlugin*>(reopened->session().instanceFor(deviceId));
    require(restored != nullptr && restored->patch == 42,
            "undo after reopening restores the musician's saved plug-in edits");
    reopened->release();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--binding-helper") return bindingHelper();
        if (argc == 2 && std::string_view(argv[1]) == "--slow-apply-helper") return slowApplyHelper();
        testAppControl(std::filesystem::absolute(argv[0]));
        testLiveDragAndSyncGuard();
        testLiveOpenPluginEditorGuard();
        testAgentToolTimeoutAfterTaken(std::filesystem::absolute(argv[0]));
        testResponseFrameLimits();
        testLoopbackStandingConsentSurvivesReconnect();
        testLivePolicyReconfigure();
        std::puts("PASS -- loopback app control, consent, review, Stop Agent and shutdown");
        return 0;
    } catch (const std::exception& exception) {
        std::printf("FAIL -- %s\n", exception.what());
        return 1;
    }
}
