// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/retirement_drain.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/Backup.h>
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <set>
#include <stdexcept>

namespace {
using namespace adi;
namespace fs = std::filesystem;
using MediaIdentity = std::pair<fs::path, std::string>;
using Identities = std::set<MediaIdentity>;
using Point = std::optional<std::int64_t>;
constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
constexpr auto vault = "RetiredForTest";
int checks = 0;
int failures = 0;

void check(bool valid, const std::string& description) {
    ++checks;
    if (!valid) {
        ++failures;
        std::printf("FAIL %s\n", description.c_str());
    }
}
void require(bool valid, const std::string& description) {
    if (!valid) throw std::runtime_error(description);
}
struct Random {
    std::uint64_t state;
    std::size_t pick(std::size_t count) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<std::size_t>(state % count);
    }
};
struct Asset {
    std::int64_t id;
    media::OwnedMediaRevision claim;
    MediaIdentity identity() const { return {claim.source.relativePath, claim.source.blake3}; }
};
struct Song {
    test::TempDirectory directory{"media_reachability_fuzz", "song"};
    fs::path root = fs::canonical(directory.path());
    std::unique_ptr<Store> store;
    media::MediaRetirementLedger ledger{"tests.reachability.fuzz"};
    std::vector<Asset> assets;

    Song() {
        StoreError error{};
        store = Store::createEmpty(root / "Song.adi", error);
        require(bool(store), "create seed project: " + std::string(toString(error)));
        store->db().exec("INSERT INTO project(id,name) VALUES(1,'History media')");
        fs::create_directory(root / "audio");
    }

    SQLite::Database& db() { return store->db(); }
    CommitResult commit(OpRequest request) {
        auto result = OpJournal(*store).commit(request);
        require(result.ok, request.opType + ": " + result.error);
        return result;
    }

    CommitResult import() {
        const auto id = static_cast<std::int64_t>(assets.size()) + 100;
        const auto relative = fs::path("audio") / ("seed-" + std::to_string(id) + ".wav");
        const auto staging = root / "stage.wav";
        const auto path = root / relative;
        {
            audio::WavWriter wave(staging, 48000, 1, audio::WavFormat::Float32);
            std::array<float, 64> samples{};
            samples.fill(static_cast<float>(id) / 512.0f);
            wave.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        }
        const auto receipt = media::publishFile(staging, path, {}, media::PublishPolicy::AtomicOnly);
        const auto stamp = media::blake3FileWithRevision(path, {});
        if (receipt.status != media::PublishStatus::published || !stamp.hash || !stamp.revision) {
            std::error_code revisionError;
            const auto rawRevision = media::readFileRevision(path, revisionError);
            throw std::runtime_error("publish a distinct owned audio revision " + std::to_string(id) +
                ": status=" + std::to_string(static_cast<int>(receipt.status)) +
                " hash error=" + std::to_string(static_cast<int>(stamp.hash.error)) +
                " raw change time=" + (rawRevision ? std::to_string(rawRevision->changed[0]) + "." +
                    std::to_string(rawRevision->changed[1]) : revisionError.message()) + ": " + receipt.error);
        }
        assets.push_back({id, {{relative, stamp.hash.hex}, *stamp.revision}});
        {
            SQLite::Transaction publish(db());
            require(ledger.recordPublication(db(), assets.back().claim, receipt), "persist normal owned media receipt");
            publish.commit();
        }
        OpRequest request;
        const auto captured = media::prepareImport(*store, path, id, 0, request);
        require(captured.ok && !captured.existing, "capture distinct source: " + captured.error);
        return commit(std::move(request));
    }

    void edit(const char* type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        (void)commit(std::move(request));
    }
    void unlink(std::int64_t id) { edit("media.unlink", {{"id", id}}); }
    void rename(std::string name) { edit("project.setName", {{"name", std::move(name)}}); }
    std::vector<std::int64_t> mediaIds() {
        std::vector<std::int64_t> ids;
        SQLite::Statement current(db(), "SELECT id FROM media_files ORDER BY id");
        while (current.executeStep()) ids.push_back(current.getColumn(0).getInt64());
        return ids;
    }

    void stageAll() {
        std::vector<media::OwnedMediaRevision> owned;
        media::ReferencedFilesResult formerlyKnown;
        for (const auto& asset : assets) {
            owned.push_back(asset.claim);
            const auto& source = asset.claim.source;
            formerlyKnown.references.push_back({source.relativePath, {}, {}, source.blake3});
        }
        const auto plan = media::planMediaRetirement(formerlyKnown, {}, owned);
        require(plan && plan.candidates.size() == assets.size(), "stage a candidate for every owned file");
        SQLite::Transaction stage(db());
        ledger.stage(db(), plan);
        stage.commit();
    }
};

Identities materializedMedia(const Store& store) {
    // Read native replay's materialized SQL directly. The inventory implementation
    // instead interprets captured rows and checkpoint manifests.
    Identities out;
    SQLite::Statement rows(store.db(), "SELECT rel_path,hash_blake3 FROM media_files WHERE embedded=0");
    while (rows.executeStep()) {
        require(!rows.isColumnNull(0), "all seed media use song-relative paths");
        out.emplace(media::pathFromUtf8(rows.getColumn(0).getString()), rows.getColumn(1).getString());
    }
    return out;
}

Identities replayReachable(Song& song, const std::string& name) {
    const auto path = song.root / ("replay-" + name + ".adi");
    {
        SQLite::Database destination(media::pathUtf8(path), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        SQLite::Backup backup(destination, song.db());
        require(backup.executeStep() == SQLITE_DONE, "capture independent replay database");
    }
    StoreError error{};
    auto replay = Store::open(path, error);
    require(bool(replay), "open independent replay: " + std::string(toString(error)));
    History history(*replay);
    const auto timeline = history.readTimeline();
    require(timeline.error.empty(), "read navigable timeline: " + timeline.error);
    std::map<std::int64_t, Point> parents;
    for (const auto& step : timeline.steps) parents.emplace(step.step.lastSeq, step.parentSeq);
    std::set<Point> boundaries;
    const auto addLine = [&](Point point) {
        while (boundaries.insert(point).second && point) {
            const auto parent = parents.find(*point);
            if (parent == parents.end()) break;
            point = parent->second;
        }
    };
    addLine(timeline.headSeq);
    if (timeline.baseSeq) addLine(timeline.baseSeq);
    if (timeline.originSeq) addLine(timeline.originSeq);
    for (const auto& step : timeline.steps) {
        if (step.onCurrentLine) addLine(step.step.lastSeq);
    }
    for (const auto& branch : timeline.branches) addLine(branch.headSeq);
    for (const auto& snapshot : timeline.snapshots) addLine(snapshot.opSeq);

    auto result = materializedMedia(*replay);
    for (const auto& point : boundaries) {
        const auto moved = history.moveTo(point, 0, prepared);
        require(moved.ok, "native replay to " + std::to_string(point.value_or(0)) + ": " + moved.error);
        result.merge(materializedMedia(*replay));
    }
    return result;
}

void compareInventory(Song& song, media::MediaReferenceScope scope,
                      const Identities& expected, const std::string& label) {
    const auto reported = media::referencedFiles(*song.store, scope);
    require(bool(reported), "list references: " + reported.error);
    Identities actual;
    for (const auto& row : reported.references) actual.emplace(row.relativePath, row.blake3);
    check(actual == expected, label + " actual=" + std::to_string(actual.size()) +
                              " replay=" + std::to_string(expected.size()));
}

void seeded(std::uint64_t seed) {
    Song song;
    Random random{seed};
    History history(*song.store);
    const auto name = "seed " + std::to_string(seed);
    (void)song.import();
    const auto namedAsset = song.assets.back();
    const auto named = history.takeSnapshot("Saved original", 0, 0);
    require(named.ok, named.error);
    song.unlink(namedAsset.id);
    (void)song.import();
    const auto droppedAsset = song.assets.back();
    require(history.undo(prepared).ok, "undo asset before branching");
    const auto forked = song.import();
    require(forked.keptRedoBranch.has_value(), "save the abandoned redo line");
    const auto beforeDrop = replayReachable(song, "before-drop");
    check(beforeDrop.contains(droppedAsset.identity()), name + " fork protects the abandoned asset");
    compareInventory(song, media::MediaReferenceScope::reachableHistory, beforeDrop, name + " before branch drop");
    require(history.dropBranch(*forked.keptRedoBranch).ok, "drop the abandoned line");
    const auto afterDrop = replayReachable(song, "after-drop");
    check(!afterDrop.contains(droppedAsset.identity()), name + " sole dropped branch releases its asset");
    compareInventory(song, media::MediaReferenceScope::reachableHistory, afterDrop, name + " after branch drop");

    for (int turn = 1; turn <= 28; ++turn) {
        const auto action = random.pick(100);
        if (action < 40) {
            (void)song.import();
        } else if (action < 62) {
            const auto ids = song.mediaIds();
            if (ids.empty()) (void)song.import();
            else song.unlink(ids.at(random.pick(ids.size())));
        } else if (action < 76 && history.canUndo()) {
            require(history.undo(prepared).ok, "undo seed edit");
        } else if (action < 84 && history.canRedo()) {
            require(history.redo(prepared).ok, "redo seed edit");
        } else if (action < 94) {
            const auto saved = history.takeSnapshot("Point " + std::to_string(turn), turn, 0);
            require(saved.ok, "retain randomized snapshot: " + saved.error);
        } else {
            auto points = history.listSnapshots();
            std::erase_if(points, [&](const auto& point) { return point.id == named.id; });
            if (!points.empty()) require(history.removeSnapshot(points.at(random.pick(points.size())).id).ok,
                                         "discard randomized named point");
        }
    }
    const auto current = song.mediaIds();
    if (std::ranges::find(current, namedAsset.id) != current.end()) song.unlink(namedAsset.id);
    for (int edit = 0; edit < 8; ++edit) song.rename("Compaction pressure " + std::to_string(edit));
    UndoRetentionPolicy policy;
    policy.maxTransactions = static_cast<std::int64_t>(5 + random.pick(3));
    const auto compacted = history.setUndoRetentionPolicy(policy);
    require(compacted.ok && compacted.removedOps > 0, "seed must compact history into materialized roots");

    (void)song.import();
    const auto keptBranchAsset = song.assets.back();
    require(history.undo(prepared).ok, "undo a distinct retained branch asset");
    require(song.import().keptRedoBranch.has_value(), "retain a seeded branch with exclusive media");
    (void)song.import();
    const auto redoAsset = song.assets.back();
    require(history.undo(prepared).ok && history.canRedo(), "retain a current Redo asset");

    const auto now = materializedMedia(*song.store);
    const auto oracle = replayReachable(song, "compacted");
    const std::array historyOnly{namedAsset.identity(), keptBranchAsset.identity(), redoAsset.identity()};
    check(std::ranges::all_of(historyOnly, [&](const auto& id) { return !now.contains(id) && oracle.contains(id); }),
          name + " snapshot, retained branch and Redo each protect distinct absent pool media");
    compareInventory(song, media::MediaReferenceScope::present, now, name + " present projection");
    compareInventory(song, media::MediaReferenceScope::reachableHistory, oracle, name + " compacted projection");

    song.stageAll();
    const auto drained = media::drainMediaRetirement(song.db(), song.ledger, song.root, vault,
        [&](SQLite::Database& db, std::stop_token stop) {
            require(&db == &song.db(), "use the guarded live connection to inventory");
            return media::referencedFiles(*song.store, stop);
        }, {}, [](const auto&, const auto&) { return media::MediaProtection::clear; }, {});
    const auto listing = media::listSongTrash(song.db(), song.ledger, song.root, vault);
    Identities moved;
    for (const auto& item : listing.entries) moved.emplace(item.source.relativePath, item.source.blake3);
    Identities expectedMoved;
    for (const auto& asset : song.assets) {
        const auto id = asset.identity();
        const auto path = song.root / id.first;
        if (oracle.contains(id)) {
            const auto after = media::blake3FileWithRevision(path, {});
            check(after.hash && after.hash.hex == id.second && after.revision == asset.claim.revision,
                  name + " protects bytes, path and native revision for " + media::pathUtf8(id.first));
        } else {
            expectedMoved.insert(id);
            check(!fs::exists(path), name + " retires unreachable " + media::pathUtf8(id.first));
        }
    }
    check(drained.errors.empty() && listing.error.empty() && moved == expectedMoved &&
              drained.pending == oracle.size() && drained.moved == expectedMoved.size(),
          name + " trash contains exactly the files beyond the replayed reachable states");
    std::printf("%s: present=%zu reachable=%zu retired=%zu\n", name.c_str(), now.size(), oracle.size(), moved.size());
}
} // namespace

int main() {
    for (const auto seed : {0x27dace19ULL, 0x607f361dULL, 0x8a58cdf3ULL}) {
        try {
            seeded(seed);
        } catch (const std::exception& error) {
            check(false, "seed " + std::to_string(seed) + ": " + error.what());
        }
    }
    std::printf("media reachability: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
