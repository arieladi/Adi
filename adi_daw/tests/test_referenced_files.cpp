// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/history.hpp"
#include "adi/history_roots.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/referenced_files.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <stdexcept>

namespace {
using namespace adi;
namespace fs = std::filesystem;
constexpr auto take = "Samples/Recorded/take.wav";
constexpr auto otherTake = "Samples/Recorded/other.wav";
int checks = 0;
int failures = 0;

void check(bool value, const char* label) {
    ++checks;
    if (value) return;
    ++failures;
    std::printf("FAIL: %s\n", label);
}

void require(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

struct Fixture {
    test::TempDirectory temp{"referenced_files", "project"};
    std::unique_ptr<Store> store;

    Fixture() {
        StoreError error{};
        store = Store::createEmpty(temp.path() / "Song.adi", error);
        require(store != nullptr, "create project");
        store->db().exec("INSERT INTO project(id,name) VALUES(1,'Original');");
        fs::create_directories(temp.path() / "Samples" / "Recorded");
    }

    void import(const fs::path& path, int id) {
        {
            audio::WavWriter writer(temp.path() / path, 48000, 1, audio::WavFormat::Float32);
            std::array<float, 128> pcm{};
            pcm.fill(static_cast<float>(id) / 100.0f);
            writer.write(pcm.data(), static_cast<std::uint32_t>(pcm.size()));
        }
        const auto imported = media::importMedia(*store, temp.path() / path, id, 0);
        require(imported.ok, "import: " + imported.error);
    }

    CommitResult rename(std::string name) {
        OpRequest request;
        request.opType = "project.setName";
        request.payload = {{"name", std::move(name)}};
        auto committed = OpJournal(*store).commit(request);
        require(committed.ok, "rename: " + committed.error);
        return committed;
    }

    bool refers(const fs::path& path) {
        const auto listed = media::referencedFiles(*store);
        require(static_cast<bool>(listed), "list references: " + listed.error);
        return std::ranges::any_of(listed.references, [&path](const auto& ref) {
            return ref.relativePath == path;
        });
    }
};

void liveRedoAndDrop() {
    Fixture project;
    History history(*project.store);
    project.import(take, 10);
    check(project.refers(take), "present pool protects the take");
    auto orphan = history_detail::checkpointState(*project.store);
    require(history.undo().ok, "undo take");
    check(project.refers(take), "the live Redo line protects an undone take");
    const auto fork = project.rename("Diverged");
    require(fork.keptRedoBranch.has_value(), "new edit keeps Redo line");
    check(project.refers(take), "the kept Redo line still protects the take");
    require(history.dropBranch(*fork.keptRedoBranch).ok, "drop kept line");
    check(!project.refers(take), "drop releases the only reachable take reference");
    check(fs::is_regular_file(project.temp.path() / take), "inventory leaves audio untouched");

    // History may physically keep a synthetic maximum to preserve its clock.
    // Retaining that object is not a route the user can follow to the audio.
    SQLite::Transaction write(project.store->db());
    const auto hash = history_detail::storeCheckpointContent(project.store->db(), orphan);
    const auto seq = history_detail::materializeRoot(*project.store, std::nullopt, hash);
    write.commit();
    check(!project.refers(take), "a detached retained baseline does not protect media");
    project.store->retainOpeningHistory(seq);
    check(project.refers(take), "the document opening point protects its stored media");
}

void namedSnapshotAndStoredRestore() {
    {
        Fixture project;
        History history(*project.store);
        project.import(take, 10);
        const auto snapshot = history.takeSnapshot("Take", 1, 0);
        require(snapshot.ok && history.undo().ok, "snapshot an imported take, then undo it");
        const auto fork = project.rename("Diverged");
        require(fork.keptRedoBranch && history.dropBranch(*fork.keptRedoBranch).ok, "drop the kept line");
        check(project.refers(take), "a named snapshot retains a take after its branch is dropped");
        require(history.removeSnapshot(snapshot.id).ok, "remove the remaining named point");
        check(!project.refers(take), "an orphaned journal tail is no longer protected");
    }
    {
        Fixture project;
        History history(*project.store);
        constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
        project.import(take, 10);
        require(history.undo().ok, "undo old take");
        project.import(otherTake, 11);
        const auto branches = history.branches();
        const auto branch = std::ranges::find_if(branches, [](const auto& line) { return !line.isCurrent; });
        require(branch != branches.end(), "find retained old take line");
        const auto restored = history.restoreKeptRedo(branch->id, prepared);
        require(restored.ok, "restore retained line: " + restored.error);
        require(history.dropBranch(branch->id).ok, "drop the line after restoring it");
        check(project.refers(otherTake), "the restore's inverse protects the departing media");
        require(history.undo(prepared).ok, "undo the stored-state restore");
        check(project.refers(take), "the restore's forward state still protects the old take");
    }
}

void compactedStateAndReadFailure() {
    Fixture project;
    History history(*project.store);
    project.import(take, 10);
    const auto snapshot = history.takeSnapshot("Take", 1, 0);
    require(snapshot.ok, "name a point before compaction");
    OpRequest unlink;
    unlink.opType = "media.unlink";
    unlink.payload = {{"id", 10}};
    const auto removed = OpJournal(*project.store).commit(unlink);
    require(removed.ok, "unlink take: " + removed.error);
    (void)project.rename("Two");
    (void)project.rename("Three");
    UndoRetentionPolicy policy;
    policy.maxTransactions = 1;
    const auto compacted = history.setUndoRetentionPolicy(policy);
    require(compacted.ok && compacted.removedOps != 0, "compact retained point");
    check(project.refers(take), "a reachable compacted snapshot protects an absent pool entry");

    const auto listed = media::referencedFiles(*project.store);
    require(static_cast<bool>(listed) && listed.references.size() == 1, "read the compacted reference");
    const auto& reference = listed.references.front();
    check(reference.blake3.size() == 64, "inventory preserves the declared content hash");
    const auto base = media::projectFolder(*project.store);
    const auto paths = media::mediaReferencePaths(base, reference);
    check(paths.size() == 2 && paths.front() == base / take && paths.back() == base / "audio" / "take.wav",
          "inventory uses playback's relative path and legacy basename fallback");

    std::stop_source cancelled;
    cancelled.request_stop();
    const auto result = media::referencedFiles(*project.store, cancelled.get_token());
    check(!result && result.references.empty(), "cancelled inventory cannot authorize retirement");
    const auto persisted = project.store->db().execAndGet("SELECT COUNT(*) FROM history_state_manifests").getInt();
    {
        SQLite::Transaction write(project.store->db());
        project.store->db().exec("UPDATE history_state_manifests SET data=X'00'");
        const auto invalid = media::referencedFiles(*project.store);
        check(!invalid && invalid.references.empty(), "damaged selected manifest cannot authorize retirement");
    }
    check(project.store->db().execAndGet("SELECT COUNT(*) FROM history_state_manifests").getInt() == persisted &&
              project.refers(take),
          "inventory joins the caller's transaction without committing or rolling it back");
}
} // namespace

int main() {
    try {
        liveRedoAndDrop();
        namedSnapshotAndStoredRestore();
        compactedStateAndReadFailure();
    } catch (const std::exception& error) {
        check(false, error.what());
    }
    std::printf("referenced files: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
