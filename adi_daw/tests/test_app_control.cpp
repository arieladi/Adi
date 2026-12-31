// SPDX-License-Identifier: AGPL-3.0-or-later

#include "adi/control/agent_runtime.hpp"
#include "adi/control/jsonrpc.hpp"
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

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--binding-helper") return bindingHelper();
        testAppControl(std::filesystem::absolute(argv[0]));
        std::puts("PASS -- loopback app control, consent, review, Stop Agent and shutdown");
        return 0;
    } catch (const std::exception& exception) {
        std::printf("FAIL -- %s\n", exception.what());
        return 1;
    }
}
