// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/history.hpp"
#include "adi/media/package_plugins.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <array>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <stdexcept>

namespace {
using namespace adi;
using namespace adi::media;
namespace fs = std::filesystem;

int failures = 0;
int checks = 0;

void check(bool value, const char* label) {
    ++checks;
    if (value) return;
    ++failures;
    std::printf("FAIL: %s\n", label);
}

void require(bool value, const std::string& label) {
    if (!value) throw std::runtime_error(label);
}

OpRequest request(const char* kind, Payload payload) {
    OpRequest op;
    op.opType = kind;
    op.payload = std::move(payload);
    return op;
}

void exactFixture() {
    test::TempDirectory folder{"package_plugins", "project"};
    StoreError error{};
    auto source = Store::createEmpty(folder.path() / "Song.adi", error);
    require(source != nullptr, toString(error));
    source->db().exec(R"sql(
        INSERT INTO project(id,name) VALUES(1,'Song');
        INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Audio');
        INSERT INTO device_chains(id,track_id) VALUES(1,1);
        INSERT INTO plugin_refs(id,format,uid,name,version,path_hint) VALUES
            (1,'vst3','Current.ID','Current Tone','3.1.4','/workstation/current.vst3'),
            (2,'au','Never.Used','Unbound','','/workstation/orphan.component'),
            (3,'clap','org.example.path','Private Device (C:/Work/private-device)','/machine/version','/machine/bin');
        INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES
            (1,1,0,1,'Device'),(2,1,1,1,'Duplicate'),(3,1,2,3,'File label');
    )sql");

    OpJournal journal(*source);
    History history(*source);
    const auto rename = [&](const char* name) {
        const auto result = journal.commit(request("project.setName", {{"name", name}}));
        require(result.ok, result.error);
    };
    const auto registerRef = [&](const char* format, const char* uid, const char* name, const char* version, const Payload& shell) {
        const Payload row = {{"id", 10}, {"format", format}, {"uid", uid}, {"name", name},
                             {"vendor", "/workstation/vendor"}, {"version", version},
                             {"subtype", "effect"}, {"path_hint", "C:/Work/private-plugin"},
                             {"is_shell", shell.is_null() ? 0 : 1}, {"shell_id", shell}};
        return request("pluginRef.register", {{"id", 10}, {"row", row}});
    };
    const auto insert = [&](const char* format, const char* uid, const char* name, const char* version, const Payload& shell) {
        const std::array ops{
            registerRef(format, uid, name, version, shell),
            request("device.insert", {{"id", 10}, {"chain", 1}, {"ord", 2}, {"ref", 10}}),
        };
        const auto result = journal.commit(ops);
        require(result.ok, result.error);
        return result.txnId;
    };
    const auto remove = [&] {
        const std::array ops{request("device.remove", {{"id", 10}}),
                             request("pluginRef.unregister", {{"id", 10}})};
        const auto result = journal.commit(ops);
        require(result.ok, result.error);
    };

    const auto archivedEdit = insert("lv2", "https://example.org/archived", "Archived Tone", "1.0", nullptr);
    const auto snapshot = history.takeSnapshot("Archived plug-in", 1, 0);
    require(snapshot.ok, snapshot.error);
    remove();
    rename("A");
    rename("B");
    auto budget = UndoRetentionPolicy{};
    budget.maxTransactions = 2;
    const auto compacted = history.setUndoRetentionPolicy(budget);
    require(compacted.ok, compacted.error);
    const auto compactTimeline = history.readTimeline();
    require(compactTimeline.error.empty() && compactTimeline.snapshots.size() == 1 &&
            compactTimeline.snapshots.front().storedStateHash &&
            std::none_of(compactTimeline.steps.begin(), compactTimeline.steps.end(),
                         [&](const auto& step) { return step.step.txnId == archivedEdit; }),
            "the archived device is present only in named checkpoint content");
    require(history.setUndoRetentionPolicy(UndoRetentionPolicy{}).ok, "restore default retention");

    {
        const std::array transient{
            registerRef("lv2", "file:///workstation/transient", "Intermediate", "", nullptr),
            request("device.insert", {{"id", 10}, {"chain", 1}, {"ord", 3}, {"ref", 10}}),
            request("device.remove", {{"id", 10}}),
            request("pluginRef.unregister", {{"id", 10}}),
        };
        const auto result = journal.commit(transient);
        require(result.ok, result.error);
    }

    const auto forkEdit = insert("clap", "org.example.fork", "Fork Tone", "2.8", nullptr);
    require(history.undo().ok, "undo device before saving its Redo branch");
    rename("Branched");
    const auto branchTimeline = history.readTimeline();
    require(branchTimeline.error.empty() &&
            std::any_of(branchTimeline.branches.begin(), branchTimeline.branches.end(),
                        [](const auto& branch) { return !branch.isCurrent && branch.keptRedoStateHash; }) &&
            std::any_of(branchTimeline.steps.begin(), branchTimeline.steps.end(),
                        [&](const auto& step) { return step.step.txnId == forkEdit &&
                                                      !step.onCurrentLine && !step.branchIds.empty(); }),
            "the saved fork retains its plug-in and a kept immutable state");
    const auto redoEdit = insert("vst2", "0x51515151", "Shell Tone", "10.0", 42);
    require(history.undo().ok && history.nextRedo() && history.nextRedo()->txnId == redoEdit,
            "current Redo reuses the archived and forked numeric reference ID");

    const auto retainedPath = folder.path() / "StagedWithUndo.adi";
    const auto currentPath = folder.path() / "StagedCurrent.adi";
    const auto retainedCopy = source->saveCopy(retainedPath, StoreFileCollision::Fail, StoreCopyPolicy::shareWithUndo);
    require(retainedCopy.ok, retainedCopy.error);
    const auto currentCopy = source->saveCopy(currentPath, StoreFileCollision::Fail, StoreCopyPolicy::share);
    require(currentCopy.ok, currentCopy.error);
    rename("Live owner advanced");
    (void)insert("clap", "org.example.late", "Live Tone", "4", nullptr);

    auto retained = Store::open(retainedPath, error);
    require(retained != nullptr, toString(error));
    auto current = Store::open(currentPath, error);
    require(current != nullptr, toString(error));

    const std::vector<PackagePlugin> now{
        {"org.example.path", "", "clap", "", {}},
        {"Current.ID", "Current Tone", "vst3", "3.1.4", {}},
    };
    const std::vector<PackagePlugin> former{
        {"org.example.fork", "Fork Tone", "clap", "2.8", {}},
        {"https://example.org/archived", "Archived Tone", "lv2", "1.0", {}},
        {"0x51515151", "Shell Tone", "vst2", "10.0", 42}
    };
    const auto currentInventory = packagePlugins(*current, false);
    check(currentInventory.error.empty() && currentInventory.current == now && currentInventory.retainedOnly.empty(),
          "ordinary share emits exactly current device identities and skips dangling pool registrations");
    const auto currentReadOfRetained = packagePlugins(*retained, false);
    check(currentReadOfRetained.error.empty() && currentReadOfRetained.current == now &&
          currentReadOfRetained.retainedOnly.empty(), "requesting current scope cannot leak retained data");
    const auto discarded = packagePlugins(*current, true);
    check(discarded.error.empty() && discarded.current == now && discarded.retainedOnly.empty(),
          "the ordinary share copy cannot recover retained dependencies it discarded");
    const auto writes = sqlite3_total_changes64(retained->db().getHandle());
    const auto stagedHead = History(*retained).head();
    {
        SQLite::Transaction pinned(retained->db(), SQLite::TransactionBehavior::DEFERRED);
        const auto projectBefore = retained->db().execAndGet("SELECT name FROM project").getString();
        const auto retainedInventory = packagePlugins(*retained, true);
        if (!retainedInventory.error.empty()) std::printf("Probe error: %s\n", retainedInventory.error.c_str());
        check(retainedInventory.error.empty() && retainedInventory.current == now &&
              retainedInventory.retainedOnly == former,
              "retained scope distinguishes compacted snapshot, saved fork and current Redo from the live owner");
        check(sqlite3_txn_state(retained->db().getHandle(), nullptr) == SQLITE_TXN_READ &&
              History(*retained).head() == stagedHead &&
              retained->db().execAndGet("SELECT name FROM project").getString() == projectBefore,
              "probe keeps the caller's exact staged read transaction and undo head");
        pinned.commit();
    }
    check(sqlite3_total_changes64(retained->db().getHandle()) == writes &&
          retained->db().execAndGet("SELECT count(*) FROM plugin_refs WHERE id=10").getInt() == 0,
          "retained inventory creates no writes on the staged copy");
    std::stop_source cancelled;
    cancelled.request_stop();
    const auto stopped = packagePlugins(*retained, true, cancelled.get_token());
    check(!stopped.error.empty() && stopped.current.empty() && stopped.retainedOnly.empty(),
          "cancelled probe returns no partial portable identities");
}

void pathShapedIdentity() {
    StoreError error{};
    auto source = Store::createEmpty(":memory:", error);
    require(source != nullptr, toString(error));
    source->db().exec(R"sql(
        INSERT INTO project(id,name) VALUES(1,'Song');
        INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Audio');
        INSERT INTO device_chains(id,track_id) VALUES(1,1);
        INSERT INTO plugin_refs(id,format,uid) VALUES(1,'lv2','FILE:///workstation/MyPrivatePlugin');
        INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Device');
    )sql");
    const auto result = packagePlugins(*source, false);
    check(!result.error.empty() && result.current.empty() && result.retainedOnly.empty() &&
          result.error.find("workstation") == std::string::npos,
          "path-shaped IDs are refused without leaking them through either data or diagnostics");
}
} // namespace

int main() {
    try {
        exactFixture();
        pathShapedIdentity();
    } catch (const std::exception& e) {
        std::printf("Fixture error: %s\n", e.what());
        return 1;
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
