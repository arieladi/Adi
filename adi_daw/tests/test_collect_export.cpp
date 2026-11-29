// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/clip_commands.hpp"
#include "adi/media/collect_export.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/media/retirement_ledger.hpp"
#include "adi/media/song_trash_dispatch.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/zip_writer.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/freeze_commands.hpp"
#include "adi/freeze_state.hpp"
#include "adi/material_commands.hpp"
#include "adi/recording_commands.hpp"
#include "adi/store.hpp"
#include "adi/digest.hpp"
#include "adi/check.hpp"
#include "adi/history.hpp"
#include "adi/history_compaction.hpp"
#include "adi/take_lane_ops.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <miniz.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <span>
#include <thread>
namespace {
using namespace adi;
namespace fs = std::filesystem;
int checks = 0, failures = 0;
void check(bool ok, const char* name) { ++checks; if (!ok) { ++failures; std::printf("FAIL %s\n", name); } }
void write(const fs::path& path, const std::string& data) { std::ofstream out(path, std::ios::binary); out << data; if (!out) throw std::runtime_error("fixture write"); }
std::string read(const fs::path& path) { std::ifstream in(path, std::ios::binary); return {std::istreambuf_iterator<char>(in), {}}; }
struct Fixture {
    adi::test::TempDirectory temp{"collect_export", "project"};
    std::unique_ptr<Store> store;
    Fixture() {
        StoreError error; store = Store::createEmpty(temp.path() / "song.adi", error);
        if (!store) throw std::runtime_error("fixture create");
        store->db().exec("INSERT INTO project(id,name) VALUES(1,'Export')");
    }
    void add(const std::string& file, const std::string& data, std::int64_t id) {
        addAt(temp.path() / media::pathFromUtf8(file), data, id);
    }
    void addAt(const fs::path& path, const std::string& data, std::int64_t id) {
        fs::create_directories(path.parent_path()); write(path, data);
        if (!media::importMedia(*store, path, id, 123).ok) throw std::runtime_error("fixture import");
    }
};
std::string quote(const fs::path& path) {
#if defined(_WIN32)
    return "\"" + path.string() + "\"";
#else
    std::string result = "'";
    for (const char c : path.string()) result += c == '\'' ? "'\\''" : std::string(1, c);
    return result + "'";
#endif
}
int cli(const std::string& args, const fs::path& log) {
    std::string command = quote(fs::path(ADI_TOOL_PATH)) + " " + args + " > " + quote(log) + " 2>&1";
#if defined(_WIN32)
    command = "\"" + command + "\"";
#endif
    return std::system(command.c_str());
}
struct ZipReader {
    std::ifstream in; mz_zip_archive zip{}; bool ready = false;
    static size_t input(void* opaque, mz_uint64 offset, void* data, size_t n) {
        auto& stream = static_cast<ZipReader*>(opaque)->in;
        stream.clear(); stream.seekg(static_cast<std::streamoff>(offset));
        stream.read(static_cast<char*>(data), static_cast<std::streamsize>(n)); return static_cast<size_t>(stream.gcount());
    }
    static size_t output(void* opaque, mz_uint64, const void* data, size_t n) {
        auto& out = *static_cast<std::ofstream*>(opaque);
        out.write(static_cast<const char*>(data), static_cast<std::streamsize>(n)); return out ? n : 0;
    }
    explicit ZipReader(const fs::path& path) : in(path, std::ios::binary | std::ios::ate) {
        if (!in) return;
        const auto size = in.tellg(); if (size < 0) return;
        zip.m_pIO_opaque = this; zip.m_pRead = input;
        ready = mz_zip_reader_init(&zip, static_cast<mz_uint64>(size), 0) != 0;
    }
    ~ZipReader() { if (ready) mz_zip_reader_end(&zip); }
    bool extract(const fs::path& dir) {
        if (!ready) return false;
        for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
            mz_zip_archive_file_stat stat{};
            if (!mz_zip_reader_file_stat(&zip, i, &stat) || stat.m_method != 0) return false;
            const auto path = dir / media::pathFromUtf8(stat.m_filename);
            fs::create_directories(path.parent_path()); std::ofstream out(path, std::ios::binary);
            if (!mz_zip_reader_extract_to_callback(&zip, i, output, &out, 0)) return false;
        }
        return true;
    }
};
std::error_code refuseRename(const fs::path&, const fs::path&) {
    return std::make_error_code(std::errc::operation_not_supported);
}
void corruptCopy(const fs::path& path) { write(path, "corrupt"); }
void failCopy(const fs::path& path) { write(path, "partial"); throw std::runtime_error("injected copy failure"); }
void concurrentDestination(const fs::path& copy) {
    write(copy.parent_path().parent_path() / "target", "another writer's output");
}
void concurrentDestinationAndFail(const fs::path& copy) {
    concurrentDestination(copy);
    failCopy(copy);
}
void publication() {
    adi::test::TempDirectory temp{"publish", "fallback"};
    const auto source = temp.path() / "source", target = temp.path() / "target";
    const std::string bytes(200000, 'p'); write(source, bytes);
    auto result = media::publishFile(source, target);
    check(result.status == media::PublishStatus::published && read(target) == bytes, "native publisher preserves bytes");
    check(!fs::exists(source), "successful publication consumes staging name");
    write(source, "new data");
    result = media::publishFile(source, target);
    check(result.status == media::PublishStatus::exists && read(target) == bytes, "native publication never clobbers");
    result = media::publishFile(source, target, {refuseRename});
    check(result.status == media::PublishStatus::exists && read(target) == bytes, "fallback never overwrites existing file");
    fs::remove(target); write(source, bytes);
    result = media::publishFile(source, target, {refuseRename, concurrentDestination},
                                media::PublishPolicy::AtomicOnly);
    check(result.status == media::PublishStatus::failed && !result.usedFallback &&
          !fs::exists(target) && read(source) == bytes,
          "atomic-only refusal reports failure without starting the copy");
    result = media::publishFile(source, target, {refuseRename});
    check(result.status == media::PublishStatus::published && result.usedFallback && read(target) == bytes, "refused rename takes verified streaming fallback");
    check(result.identity.has_value(), "verified publication reports destination identity");
    check(!fs::exists(source), "fallback consumes staging only after verification");
    fs::remove(target); write(source, bytes);
    result = media::publishFile(source, target, {refuseRename, corruptCopy});
    check(result.status == media::PublishStatus::failed, "fallback rehash catches corrupted target");
    check(!fs::exists(target) && read(source) == bytes, "hash failure removes target and retains source");
    result = media::publishFile(source, target, {refuseRename, failCopy});
    check(result.status == media::PublishStatus::failed, "fallback reports injected copy failure");
    check(!fs::exists(target), "failed fallback removes partial target");
    result = media::publishFile(source, target, {refuseRename, concurrentDestination});
    check(result.status == media::PublishStatus::exists && read(target) == "another writer's output",
          "late fallback collision leaves the other writer's output intact");
    check(read(source) == bytes, "late collision retains the original stage");
    fs::remove(target);
    result = media::publishFile(source, target, {refuseRename, concurrentDestinationAndFail});
    check(result.status == media::PublishStatus::failed && read(target) == "another writer's output",
          "fallback failure cleanup never touches a concurrently published destination");
    check(read(source) == bytes, "failed copy retains the original stage");
    check(std::distance(fs::directory_iterator(temp.path()), fs::directory_iterator{}) == 2,
          "private copy staging is removed on success, collision and failure");
}
void collectionCancellation() {
    using media::ArchivePhase;
    Fixture f;
    f.add("one.wav", "first sample", 1);
    f.add("two.wav", "second sample", 2);
    const auto before = digestProject(*f.store).text;
    const auto output = f.temp.path() / "portable.zip";
    const auto phaseName = [](ArchivePhase phase) {
        switch (phase) {
            case ArchivePhase::Snapshot: return "Snapshot";
            case ArchivePhase::CollectMedia: return "CollectMedia";
            case ArchivePhase::WriteArchive: return "WriteArchive";
            case ArchivePhase::Publish: return "Publish";
        }
        return "Unknown";
    };
    for (const auto phase : {ArchivePhase::Snapshot, ArchivePhase::CollectMedia,
                             ArchivePhase::WriteArchive, ArchivePhase::Publish}) {
        std::stop_source stop;
        bool sawBoundary = false;
        std::optional<media::ArchiveProgress> lastProgress;
        const auto result = media::collectExport(f.store->path(), output, {stop.get_token(),
            [&](media::ArchiveProgress progress) {
                lastProgress = progress;
                if (progress.phase != phase ||
                    (phase == ArchivePhase::WriteArchive && progress.entriesWritten == 0)) return;
                sawBoundary = true;
                stop.request_stop();
            }});
        const bool outputExists = fs::exists(output);
        const bool cancelled = sawBoundary && result.cancelled && !result.ok && !outputExists;
        if (!cancelled) {
            std::printf("Archive cancellation requested at %s, last progress %s (%zu entries), "
                        "reached=%d cancelled=%d ok=%d output=%d: %s\n",
                        phaseName(phase),
                        lastProgress ? phaseName(lastProgress->phase) : "(none)",
                        lastProgress ? lastProgress->entriesWritten : 0,
                        sawBoundary, result.cancelled, result.ok, outputExists, result.error.c_str());
        }
        check(cancelled, "cancellation at a worker boundary publishes no archive");
        bool stageRemains = false;
        for (const auto& entry : fs::directory_iterator(f.temp.path()))
            stageRemains = stageRemains || entry.path().filename().string().starts_with(".adi-media-");
        check(!stageRemains && digestProject(*f.store).text == before,
              "cancel discards private files and leaves the open source intact");
    }

    bool beforePublish = false;
    const auto late = media::collectExport(f.store->path(), output, {{},
        [&](media::ArchiveProgress progress) {
            if (progress.phase != ArchivePhase::Publish) return;
            beforePublish = progress.entriesWritten == 3;
            write(output, "another writer's ZIP");
        }});
    check(beforePublish && !late.ok && !late.cancelled && read(output) == "another writer's ZIP",
          "a late arrival after ZIP finalization survives exclusive publication");
}

void collection() {
    Fixture f;
    f.add("one/clip.wav", std::string(140000,'A') + "first", 1);
    f.add("two/CLIP.wav", std::string(140000,'B') + "second", 2);
    const auto before = digestProject(*f.store).text;
    const auto original = media::mediaRow(f.store->db(), 1);
    const auto zip = f.temp.path() / "portable.zip";
    check(fs::exists(f.temp.path() / "song.adi-wal"), "source WAL exists with uncheckpointed data");
    const auto result = cli("collect-export " + quote(f.store->path()) + " " + quote(zip), f.temp.path() / "collect.log");
    if (result != 0) std::printf("CLI diagnostic: %s\n", read(f.temp.path() / "collect.log").c_str());
    check(result == 0, "collect-export CLI succeeds with live source WAL");
    check(digestProject(*f.store).text == before && media::mediaRow(f.store->db(),1) == original, "collection never rewrites rows in original database");
    ZipReader archive(zip);
    check(archive.ready && mz_zip_is_zip64(&archive.zip), "collection produces ZIP64");
    const auto extracted = f.temp.path() / "elsewhere";
    check(archive.extract(extracted), "extract all archive entries with STORE methods and CRC verification");
    StoreError error; auto copy = Store::open(extracted / "song.adi", error, true);
    check(copy != nullptr, "extracted adi opens without its original WAL");
    if (copy) {
        check(copy->db().execAndGet("SELECT COUNT(*) FROM media_files").getInt() == 2, "backup included both committed WAL rows");
        check(checkProject(*copy, true).clean(), "extracted project check is clean including media hashes");
        const auto a = media::mediaRow(copy->db(),1), b = media::mediaRow(copy->db(),2);
        const auto named = [](const Payload& row) {
            return media::pathFromUtf8(row.at("rel_path").get<std::string>()).filename();
        };
        check((named(a) == "clip.wav" && named(b) == "CLIP (2).wav") ||
              (named(b) == "CLIP.wav" && named(a) == "clip (2).wav"),
              "the ZIP keeps both names recognizable when they clash on a case-insensitive system");
        bool resolved = true;
        for (const auto& row : {a,b}) {
            const auto path = media::pathFromUtf8(row.at("rel_path").get<std::string>());
            const auto hash = media::blake3File(extracted / path);
            resolved &= path.begin()->string() == "audio" && !path.is_absolute() && row.at("abs_path_hint").is_null() && hash && hash.hex == row.at("hash_blake3").get<std::string>();
        }
        check(resolved, "every exported media path resolves relative to extracted adi folder");
        copy.reset();
        check(cli("check " + quote(extracted / "song.adi"), f.temp.path() / "check.log") == 0, "adi_tool check extracted project exits zero");
    }
    const auto zipHash = media::blake3File(zip).hex;
    check(!media::collectExport(f.store->path(), zip).ok && media::blake3File(zip).hex == zipHash, "existing output is never overwritten");
    write(f.temp.path() / "one/clip.wav", "tampered");
    const auto bad = f.temp.path() / "bad.zip";
    check(cli("collect-export " + quote(f.store->path()) + " " + quote(bad), f.temp.path() / "bad.log") != 0, "hash mismatch makes CLI fail");
    check(read(f.temp.path() / "bad.log").find("clip.wav") != std::string::npos, "mismatch diagnostic names offending file");
    check(!fs::exists(bad), "hash mismatch leaves no partial zip");
    check(digestProject(*f.store).text == before, "failed export also leaves original unchanged");
    check(!checkProject(*f.store, true).clean(), "external-media check detects replaced source");
    fs::remove(f.temp.path() / "one/clip.wav");
    const auto missing = media::collectExport(f.store->path(), bad);
    check(!missing.ok && !fs::exists(bad), "missing source leaves no archive");
    bool staged = false; for (const auto& e : fs::directory_iterator(f.temp.path())) staged |= e.path().filename().string().starts_with(".adi-media-");
    check(!staged, "success and failure clean private staging directories");
}
void moveNamesFilesUsedInPlace() {
    Fixture f;
    adi::test::TempDirectory library{"collect_export", "outside_library"};
    f.add("Samples/Recorded/local-take.bin", "project-local bytes", 1);
    const auto current = library.path() / "outside-current.bin";
    const auto historyOnly = library.path() / "outside-history.bin";
    write(current, "external current bytes");
    write(historyOnly, "external historical bytes");
    check(media::importMedia(*f.store, current, 2, 123).ok &&
          media::importMedia(*f.store, historyOnly, 3, 123).ok && History(*f.store).undo().ok,
          "a current file and a file needed only by history are used in place");
    const auto before = digestProject(*f.store).text;
    const auto result = f.store->collectAndExport(f.temp.path() / "portable.zip", true);
    check(result.ok && result.warning.find("outside-current.bin") != std::string::npos &&
          result.warning.find("outside-history.bin") != std::string::npos &&
          result.warning.find("local-take.bin") == std::string::npos,
          "move preflight names both files used in place, including the history-only file");
    check(digestProject(*f.store).text == before, "move preflight leaves the source database unchanged");

    fs::remove(historyOnly);
    const auto failedOutput = f.temp.path() / "missing.zip";
    const auto failed = f.store->collectAndExport(failedOutput, true);
    check(!failed.ok && !fs::exists(failedOutput) &&
          failed.warning.find("outside-current.bin") != std::string::npos &&
          failed.warning.find("outside-history.bin (unavailable)") != std::string::npos,
          "move preflight names files used in place even when an outside file is missing");

    const auto presentOnly = f.store->collectAndExport(f.temp.path() / "present.zip");
    check(presentOnly.ok && presentOnly.warning.find("outside-current.bin") != std::string::npos &&
          presentOnly.warning.find("outside-history.bin") == std::string::npos,
          "the present-state package checks only the media it will carry");

    std::stop_source stop;
    std::string preflight;
    bool beganCopyingMedia = false;
    bool beganWritingArchive = false;
    const auto cancelledOutput = f.temp.path() / "cancelled.zip";
    const auto cancelled = media::collectExport(f.store->path(), cancelledOutput, {stop.get_token(),
        [&](media::ArchiveProgress progress) {
            beganWritingArchive |= progress.phase == media::ArchivePhase::WriteArchive;
        },
        [&](std::string_view report) {
            preflight = report;
            for (const auto& entry : fs::directory_iterator(f.temp.path()))
                if (entry.path().filename().string().starts_with(".adi-media-"))
                    beganCopyingMedia |= fs::exists(entry.path() / "project/audio/outside-current.bin");
            stop.request_stop();
        }});
    check(cancelled.cancelled && !beganCopyingMedia && !beganWritingArchive && !fs::exists(cancelledOutput) &&
          preflight.find("outside-current.bin") != std::string::npos && preflight == cancelled.warning,
          "the move check reports before copying and can cancel publication");

    write(historyOnly, "external historical bytes");
    const auto collected = f.store->collectAllAndSave();
    check(collected.ok && collected.warning.find("outside-current.bin") != std::string::npos &&
          collected.warning.find("outside-history.bin") != std::string::npos &&
          f.store->collectAllAndSave().warning.empty(),
          "in-place collection names the outside files once and then uses only song-local copies");
}

void archiveEstimatesMediaBeforeCopying() {
    Fixture song;
    test::TempDirectory library{"collect_export", "preflight_size"};
    song.add("Samples/Recorded/current.bin", "current", 1);
    const auto outside = library.path() / "outside.bin";
    const auto historical = library.path() / "past.bin";
    song.addAt(outside, "outside sample", 2);
    song.addAt(historical, "history-only sample", 3);
    OpRequest detach;
    detach.opType = "media.unlink";
    detach.payload = {{"id", 3}};
    check(OpJournal(*song.store).commit(detach).ok,
          "archive size fixture retains the past file only in Undo");
    const auto presentBytes = fs::file_size(song.temp.path() / "Samples/Recorded/current.bin") + fs::file_size(outside);
    for (const bool includeUndo : {false, true}) {
        std::optional<media::CollectionEstimate> estimate;
        bool copiedMedia = false;
        std::stop_source afterPreflight;
        media::ArchiveControl control;
        control.stop = afterPreflight.get_token();
        control.sizePreflight = [&](media::CollectionEstimate observed) {
            estimate = observed;
            for (const auto& entry : fs::directory_iterator(song.temp.path())) {
                if (!entry.path().filename().string().starts_with(".adi-media-")) continue;
                const auto audio = entry.path() / "project/audio";
                if (fs::exists(audio)) copiedMedia |= !fs::is_empty(audio);
            }
            afterPreflight.request_stop();
        };
        const auto target = song.temp.path() / (includeUndo ? "history.zip" : "present.zip");
        const auto result = media::collectExport(song.store->path(), target, control, includeUndo);
        check(estimate && estimate->allAvailable && estimate->files == (includeUndo ? 3u : 2u) &&
              estimate->audioBytes == presentBytes + (includeUndo ? fs::file_size(historical) : 0u),
              "the package check measures unique verified files in the selected Undo scope");
        check(result.cancelled && !fs::exists(target) && !copiedMedia,
              "the size can be shown and cancelled before copying media or publishing the package");
    }
    fs::remove(historical);
    std::optional<media::CollectionEstimate> incomplete;
    media::ArchiveControl checkMissing;
    checkMissing.sizePreflight = [&](const auto estimate) { incomplete = estimate; };
    const auto target = song.temp.path() / "missing-history.zip";
    const auto refused = media::collectExport(song.store->path(), target, checkMissing, true);
    check(incomplete && !incomplete->allAvailable && incomplete->files == 2u && incomplete->audioBytes == presentBytes &&
          !refused.ok && refused.warning.find("past.bin (unavailable)") != std::string::npos && !fs::exists(target),
          "the preflight reports available bytes and names a missing history file before refusing the package");
}

void moveReportsPhysicalOutsideLocation() {
    Fixture f;
    adi::test::TempDirectory library{"collect_export", "linked_library"};
    f.add("looks-local.bin", "linked media bytes", 1);
    const auto external = library.path() / "actual-external.bin";
    write(external, "linked media bytes");
    const auto alias = f.temp.path() / "looks-local.bin";
    fs::remove(alias);
    std::error_code linkError;
    fs::create_symlink(external, alias, linkError);
    if (linkError) {
#if defined(_WIN32)
        std::printf("SKIP move preflight symlink fixture unavailable: %s\n", linkError.message().c_str());
#else
        check(false, "move preflight symlink fixture is available");
#endif
        return;
    }
    const auto result = f.store->collectAndExport(f.temp.path() / "linked.zip");
    check(result.ok && result.warning.find("actual-external.bin") != std::string::npos,
          "preflight names the physical file outside the song even when a stored location looks local");
}

void moveReportsOutsideHistoryForOwnedBytes() {
    Fixture f;
    adi::test::TempDirectory library{"collect_export", "same_content"};
    const auto external = library.path() / "old-location.bin";
    const auto owned = f.temp.path() / "Samples/owned.bin";
    write(external, "shared content");
    fs::create_directories(owned.parent_path());
    write(owned, "shared content");
    check(media::importMedia(*f.store, external, 1, 123).ok && media::relinkMedia(*f.store, 1, owned).ok,
          "relink keeps the previous outside path for the same digest in Undo");

    const auto withHistory = f.store->collectAndExport(f.temp.path() / "history.zip", true);
    const auto presentOnly = f.store->collectAndExport(f.temp.path() / "present.zip");
    check(withHistory.ok && withHistory.warning.find("old-location.bin") != std::string::npos &&
          presentOnly.ok && presentOnly.warning.find("old-location.bin") == std::string::npos,
          "the move check names the old outside location only when including history");

    fs::remove(external);
    const auto recovered = f.store->collectAndExport(f.temp.path() / "recovered.zip", true);
    check(recovered.ok && recovered.warning.find("old-location.bin (unavailable)") != std::string::npos,
          "a known outside location remains named and the owned bytes supply its content");
}
bool resolves(Store& store,std::int64_t id) {
    std::string error;
    return !media::resolveMedia(media::projectFolder(store),media::mediaRow(store.db(),id),error).empty();
}
void collectEnrolsOnlyNewOwnedMedia() {
    Fixture song;
    test::TempDirectory library{"collect_export", "ownership_enrollment"};
    song.add("Samples/Recorded/already-present.bin", "existing song-owned source", 1);
    song.addAt(library.path() / "new.bin", "outside bytes for a managed copy", 2);
    song.addAt(library.path() / "reused.bin", "verify existing publication", 3);
    const auto audio = song.temp.path() / "audio";
    fs::create_directory(audio);
    write(audio / "reused.bin", "verify existing publication");
    const auto ledger = media::MediaRetirementLedger::forStore("test.collect.ownership", *song.store);
    check(song.store->configureSongTrash({"FixtureVault", ledger, 31, [](media::SongTrashRetirementJob) {}}),
          "configure the song before ordinary Collect");
    const auto original = media::blake3FileWithRevision(library.path() / "new.bin", {});
    const auto reused = media::blake3FileWithRevision(audio / "reused.bin", {});
    const auto before = digestProject(*song.store).text;
    auto& db = song.store->db();
    db.exec("CREATE TEMP TRIGGER fail_collect_receipt BEFORE INSERT ON adi_meta "
            "WHEN NEW.key='test.collect.ownership' BEGIN SELECT RAISE(ABORT,'reject ownership receipt'); END");
    const auto refused = song.store->collectAllAndSave();
    check(!refused.ok && refused.error.find("reject ownership receipt") != std::string::npos &&
          digestProject(*song.store).text == before && ledger.load(db).owned.empty(),
          "collect rolls back path changes with its failed ownership receipt");
    db.exec("DROP TRIGGER fail_collect_receipt");
    // The existing publish rollback conservatively leaves verified bytes in
    // place where a path-bound remove is unavailable. Remove only this fixture.
    fs::remove(audio / "new.bin");
    const auto copied = song.store->collectAllAndSave();
    const auto owned = ledger.load(db).owned;
    const auto proof = media::blake3FileWithRevision(audio / "new.bin", {});
    check(copied.ok && owned.size() == 1 && owned.front().source.relativePath == "audio/new.bin" &&
          proof.hash && proof.hash.hex == owned.front().source.blake3 && proof.revision == owned.front().revision,
          "collect records only the fresh verified owned copy with its native revision");
    check(resolves(*song.store, 1) && resolves(*song.store, 2) && resolves(*song.store, 3),
          "collect resolves both owned and reused files after enrollment");
    std::error_code pathError;
    check(original.revision && media::readFileRevision(library.path() / "new.bin", pathError) == original.revision &&
              reused.revision && media::readFileRevision(audio / "reused.bin", pathError) == reused.revision,
          "ordinary Collect preserves the outside original and the already present copy");
}
void collectTakeLaneMedia() {
    Fixture f;
    auto& store = *f.store;
    store.db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Audio')");
    OpJournal journal(store);
    fs::create_directory(f.temp.path() / "recordings");
    const auto otherFile = f.temp.path() / "recordings/pass.wav";
    const auto chosenFile = f.temp.path() / "recordings/chosen.wav";
    constexpr std::uint32_t frames = 480;
    for (const auto& file : {otherFile, chosenFile}) {
        std::array<float, frames> samples{};
        samples.fill(file == otherFile ? 0.25f : 0.5f);
        audio::WavWriter writer(file, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), frames);
    }
    if (!media::importMedia(store, otherFile, 1, 123).ok || !media::importMedia(store, chosenFile, 2, 123).ok ||
        !journal.commit(createTakeLane(store, 2, 1, "Alternate pass")).ok ||
        !journal.commit(createTakeLane(store, 4, 1, "Chosen pass")).ok)
        throw std::runtime_error("take-lane fixture setup failed");
    store.db().exec("INSERT INTO clips(id,track_id,lane_id,kind,time_base,pos_ns,length_ns) "
                    "VALUES(3,1,2,'audio',1,0,10000000),(5,1,4,'audio',1,0,10000000);"
                    "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(3,1,0,480);"
                    "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(5,2,0,480)");
    const auto choose = clip_edit::prepareChooseTake(store, 5, 48000);
    check(clip_edit::commitPrepared(store, choose).ok, "CT-04: choose one pass before collection");

    OpRequest unlink;
    unlink.opType = "media.unlink";
    unlink.payload = {{"id",1}};
    const auto head = History(store).head();
    check(!journal.commit(unlink).ok && History(store).head() == head && resolves(store, 1),
          "CT-01: a take lane alone keeps its media in use and refusing unlink makes no edit");

    const auto zip = f.temp.path() / "take.zip";
    check(media::collectExport(store.path(), zip).ok, "CT-01: collect take lane without Undo history");
    const auto extracted = f.temp.path() / "extracted";
    ZipReader archive(zip);
    check(archive.extract(extracted), "CT-01: extract collected take lane");
    StoreError error;
    const auto copy = Store::open(extracted / "song.adi", error, true);
    check(copy && !History(*copy).canUndo() && !History(*copy).canRedo() &&
          copy->db().execAndGet("SELECT count(*) FROM ops WHERE op_type <> 'history.root'").getInt() == 0,
          "CT-04: the collected project has a fresh baseline with no editable history");
    check(copy && copy->db().execAndGet("SELECT count(*) FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
                                "WHERE c.lane_id=2 AND a.media_id=1").getInt() == 1 && resolves(*copy, 1),
          "CT-01: project data and bytes for the take lane survive collection without its journal");
    check(copy && copy->db().execAndGet("SELECT count(*) FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
                                      "WHERE c.lane_id IS NULL AND a.media_id=2 AND c.length_ns=10000000 "
                                      "AND c.fade_in_ticks=0 AND c.fade_out_ticks=0").getInt() == 1 && resolves(*copy, 2),
          "CT-04: the chosen comp stays dry in a collected project with no history");

    OpRequest remove;
    remove.opType = "lane.delete";
    remove.payload = {{"id",2}};
    check(journal.commit(remove).ok && journal.commit(unlink).ok &&
          fs::exists(otherFile),
          "CT-01: the last take reference releases the pool row and leaves the source file");
}
std::string identities(Store& store) {
    std::string result;
    SQLite::Statement rows(store.db(),"SELECT seq,txn_id,actor,op_type FROM ops ORDER BY seq");
    while(rows.executeStep())for(int col=0;col<4;++col)result+=rows.getColumn(col).getString()+"|";
    return result;
}
void collectKeepsOwnedMedia() {
    Fixture f;
    adi::test::TempDirectory library{"collect_export", "dedup_library"};
    const auto owned = f.temp.path() / "Samples/Recorded/take.bin";
    const auto outside = library.path() / "sample.bin";
    f.addAt(owned, "project recording", 1);
    f.addAt(outside, "external sample", 2);
    for (const auto id : {3, 4}) {
        const auto imported = media::importMedia(*f.store, outside, id, 123);
        check(imported.ok && imported.existing && imported.mediaId == 2, "repeat import reuses the per-song hash identity");
    }
    const auto history = identities(*f.store);
    const auto result = f.store->collectAllAndSave();
    check(result.ok && media::mediaRow(f.store->db(), 1).at("rel_path") == "Samples/Recorded/take.bin" &&
          read(owned) == "project recording", "collection keeps a verified recording at its existing song path");
    const auto collected = f.temp.path() / "audio";
    check(fs::is_directory(collected) &&
          std::distance(fs::directory_iterator(collected), fs::directory_iterator{}) == 1 &&
          read(collected / "sample.bin") == "external sample", "collection copies the external content once with no recording duplicate");
    check(identities(*f.store) == history, "keeping or copying verified content appends no history step");
    fs::remove(outside);
    const auto before = digestProject(*f.store).text;
    check(f.store->collectAllAndSave().ok && digestProject(*f.store).text == before &&
          resolves(*f.store, 1) && resolves(*f.store, 2), "collecting again preserves both verified sources and their captured paths");

    const auto zip = f.temp.path() / "owned.zip";
    check(f.store->collectAndExport(zip).ok, "export still collects the owned recording into its private stage");
    fs::remove(owned);
    fs::remove_all(collected);
    ZipReader archive(zip);
    const auto unpacked = f.temp.path() / "owned-unpacked";
    check(archive.extract(unpacked) && mz_zip_reader_get_num_files(&archive.zip) == 3,
          "the portable archive stores exactly two audio files and the song");
    StoreError error{};
    auto copy = Store::open(unpacked / "song.adi", error, true);
    check(copy && checkProject(*copy, true).clean(), "the portable copy verifies without the source song folder");
}
void collectReusesOwnedHistoryLocation() {
    Fixture f;
    adi::test::TempDirectory library{"collect_export", "dedup_history"};
    const auto owned = f.temp.path() / "Samples/Recorded/take.bin";
    const auto outside = library.path() / "alias.bin";
    f.addAt(owned, "one hash", 1);
    write(outside, "one hash");
    check(media::relinkMedia(*f.store, 1, outside).ok, "the current location is external and Undo remembers the song file");
    check(f.store->collectAllAndSave().ok &&
          media::mediaRow(f.store->db(), 1).at("rel_path") == "Samples/Recorded/take.bin" &&
          !fs::exists(f.temp.path() / "audio"), "collection reuses the song-owned copy already captured for this hash");
    fs::remove(outside);
    History history(*f.store);
    check(history.undo().ok && resolves(*f.store, 1) && history.redo().ok && resolves(*f.store, 1),
          "both sides of relink retain the verified song location");
}
void collectRevalidatesOwnedMedia() {
    {
        Fixture f;
        const auto path = f.temp.path() / "Samples/Recorded/retained.bin";
        f.addAt(path, "first", 1);
        const auto before = digestProject(*f.store).text;
        const auto result = f.store->collectAllAndSave({{}, {}, [&](std::string_view) { write(path, "later"); }});
        check(!result.ok && result.error.find("owned media changed during collection") != std::string::npos &&
              digestProject(*f.store).text == before && !fs::exists(f.temp.path() / "audio"),
              "collection refuses a same-length edit to an owned file during preflight");
    }
    Fixture f;
    adi::test::TempDirectory library{"collect_export", "retained_outside"};
    const auto path = f.temp.path() / "Samples/Recorded/retained.bin";
    const auto outside = library.path() / "same-bytes.bin";
    f.addAt(path, "first", 1);
    write(outside, "first");
    const auto link = path.parent_path() / "next.bin";
    std::error_code linkError;
    fs::create_symlink(outside, link, linkError);
    if (linkError) {
#if defined(_WIN32)
        std::printf("SKIP owned media symlink fixture unavailable: %s\n", linkError.message().c_str());
#else
        check(false, "owned media symlink fixture is available");
#endif
        return;
    }
    const auto before = digestProject(*f.store).text;
    const auto result = f.store->collectAllAndSave({{}, {}, [&](std::string_view) {
        fs::remove(path);
        fs::rename(link, path);
    }});
    check(!result.ok && result.error.find("owned media changed during collection") != std::string::npos &&
          digestProject(*f.store).text == before && read(outside) == "first",
          "collection refuses a retained path redirected outside the song even with a matching hash");
}
void collectActiveAndHistory() {
    Fixture f;
    adi::test::TempDirectory library{"collect_export", "branch_library"};
    f.addAt(library.path()/"current.bin","current data",1);
    f.addAt(library.path()/"undo.bin","undo data",2);
    OpRequest unlink;unlink.opType="media.unlink";unlink.payload={{"id",2}};
    check(OpJournal(*f.store).commit(unlink).ok,"unlink fixture keeps its inverse's media row");
    History history(*f.store);
    f.addAt(library.path()/"branch.bin","inactive branch data",3);
    check(history.undo().ok,"leave one imported asset only on an inactive history branch");
    OpRequest rename;rename.opType="project.setName";rename.payload={{"name","Fork"}};
    check(OpJournal(*f.store).commit(rename).ok,"fork from the current pool without branch media");
    std::int64_t firstBranch=0;
    for(const auto& branch:history.branches())if(!branch.isCurrent)firstBranch=branch.id;
    const auto ids=identities(*f.store);
    const auto result=f.store->collectAllAndSave();
    if(!result.ok)std::printf("collection diagnostic: %s\n",result.error.c_str());
    check(result.ok,"Collect All and Save includes current, unlinked and inactive branch media");
    check(identities(*f.store)==ids,"collection preserves every op identity, transaction and branch without appending an op");
    check(std::distance(fs::directory_iterator(f.temp.path()/"audio"),fs::directory_iterator{})==3,"one verified audio file is collected per distinct history hash");
    const auto before=digestProject(*f.store).text;
    check(f.store->collectAllAndSave().ok && digestProject(*f.store).text==before,"collection is idempotent");
    fs::remove_all(library.path());
    check(resolves(*f.store,1),"current audio resolves after original media is removed");
    check(history.switchToBranch(firstBranch).ok && resolves(*f.store,3),"inactive branch imports resolve after original media is removed");
    check(history.undo().ok && history.undo().ok && resolves(*f.store,2),"undo unlink restores a collected media path");
    check(history.redo().ok && history.undo().ok && resolves(*f.store,2),"redo and undo retain portable captured paths");
    const auto current=media::mediaRow(f.store->db(),1);
    check(current.at("abs_path_hint").is_null() && current.at("rel_path")=="audio/current.bin",
          "collected paths keep the original basename with no external absolute hints");
    check(f.store->close(),"collected WAL folds on close");f.store.reset();
    const auto moved=f.temp.path()/"moved";fs::create_directory(moved);
    fs::rename(f.temp.path()/"song.adi",moved/"song.adi");fs::rename(f.temp.path()/"audio",moved/"audio");
    StoreError error{};f.store=Store::open(moved/"song.adi",error);
    check(f.store && resolves(*f.store,1) && resolves(*f.store,2),"moving just the project and audio directory preserves playback sources");
}
void collectionRefusals() {
    Fixture f;
    adi::test::TempDirectory library{"collect_export", "refusal_library"};
    f.addAt(library.path()/"a.bin","first",1);f.addAt(library.path()/"b.bin","second",2);
    const auto before=digestProject(*f.store).text;
    const auto a=media::mediaRow(f.store->db(),1),b=media::mediaRow(f.store->db(),2);
    const bool missingB=a.at("hash_blake3").get<std::string>()<b.at("hash_blake3").get<std::string>();
    const auto missing=library.path()/(missingB?"b.bin":"a.bin");
    fs::remove(missing);
    const auto missingResult=f.store->collectAllAndSave();
    check(!missingResult.ok,"a missing asset aborts collection");
    check(digestProject(*f.store).text==before,"failed collection leaves all rows and captured paths unchanged");
    check(!fs::exists(f.temp.path()/"audio"),"a missing sample fails before collection publishes any files");
    write(missing,missingB?"second":"first");
    f.store->db().exec("CREATE TRIGGER refuse_collection BEFORE UPDATE OF rel_path ON media_files BEGIN SELECT RAISE(ABORT,'injected update failure'); END");
    const auto sqlResult=f.store->collectAllAndSave();
    const bool reportsRetained = sqlResult.warning.find("rollback retained or changed public media") != std::string::npos;
#if defined(_WIN32)
    check(!sqlResult.ok && !reportsRetained && fs::is_empty(f.temp.path()/"audio"),"SQL failure after copying removes all files published by collection");
#else
    check(!sqlResult.ok && reportsRetained && !fs::is_empty(f.temp.path()/"audio"),"SQL failure retains and reports public media without pathname unlink");
    fs::remove_all(f.temp.path()/"audio");fs::create_directory(f.temp.path()/"audio");
#endif
    check(digestProject(*f.store).text==before,"SQL failure restores pool and captured path bytes");
    f.store->db().exec("DROP TRIGGER refuse_collection");
    const auto aTarget=f.temp.path()/"audio"/"a.bin";
    const auto bTarget=f.temp.path()/"audio"/"b.bin";
    write(aTarget,"first");write(bTarget,"keep wrong existing file");
    check(f.store->collectAllAndSave().ok && read(aTarget)=="first" && read(bTarget)=="keep wrong existing file",
          "an occupied basename with different content survives collection");
    check(media::mediaRow(f.store->db(),1).at("rel_path")=="audio/a.bin" &&
          media::mediaRow(f.store->db(),2).at("rel_path")=="audio/b (2).bin" &&
          read(f.temp.path()/"audio"/"b (2).bin")=="second", "reuse matching content and suffix the name of the other sample");
    const auto collected=digestProject(*f.store).text;
    check(f.store->collectAllAndSave().ok && digestProject(*f.store).text==collected &&
          std::distance(fs::directory_iterator(f.temp.path()/"audio"),fs::directory_iterator{})==3,
          "a second collection reuses the suffixed destination");
    {
        SQLite::Transaction transaction(f.store->db());
        check(!f.store->collectAllAndSave().ok,"collection refuses an active transaction");
        check(!f.store->collectAndExport(f.temp.path()/"uncommitted.zip").ok,"ZIP Store call refuses uncommitted state");
    }
    {
        SQLite::Statement live(f.store->db(),"SELECT id FROM media_files");
        check(!f.store->collectAllAndSave().ok,"collection refuses live SQL statements");
    }
    StoreError error{};auto ro=Store::open(f.store->path(),error,true);
    check(ro && !ro->collectAllAndSave().ok,"read-only collection is refused");
    const auto zip=f.temp.path()/"readonly.zip";
    check(ro && ro->collectAndExport(zip).ok,"read-only Store can collect and export a private copy");
    check(!ro->collectAndExport(zip).ok,"Store ZIP export never overwrites output");
    ro.reset();check(f.store->close(),"collection fixture closes");
    check(!f.store->collectAllAndSave().ok && !f.store->collectAndExport(f.temp.path()/"closed.zip").ok,"closed Store collection calls fail cleanly");
}
void collectRelink() {
    Fixture f;
    adi::test::TempDirectory library{"collect_export", "relink_library"};
    const auto original=library.path()/"original.bin";
    const auto moved=library.path()/"moved.bin";
    f.addAt(original,"relinked bytes",8);
    write(moved,"relinked bytes");
    check(media::relinkMedia(*f.store,8,moved).ok,"collection relink fixture");
    check(f.store->collectAllAndSave().ok,"collection rewrites both captured relink paths");
    fs::remove(original);fs::remove(moved);
    History history(*f.store);
    check(history.undo().ok && resolves(*f.store,8),"collected relink inverse resolves without its original source");
    check(history.redo().ok && resolves(*f.store,8),"collected relink forward path stays portable");
}
void exportHistory() {
    Fixture f;f.add("elsewhere/hidden.bin","only in history",7);
    History history(*f.store);check(history.undo().ok,"ZIP fixture has media only in history");
    const auto before=digestProject(*f.store).text,ids=identities(*f.store);
    const auto zip=f.temp.path()/"history.zip";
    f.store->db().exec("INSERT INTO agent_requests(txn_id,request,created_utc) "
                       "SELECT MAX(txn_id),'TEST_ARCHIVE_AGENT_REQUEST',0 FROM ops;");
    check(f.store->collectAndExport(zip, true).ok,"Store ZIP export with Undo collects history-only media");
    check(digestProject(*f.store).text==before && identities(*f.store)==ids,"ZIP export leaves live source pool and history unchanged");
    ZipReader archive(zip);const auto unpacked=f.temp.path()/"unpacked";
    check(archive.extract(unpacked),"history ZIP extracts");
    fs::remove_all(f.temp.path()/"elsewhere");
    StoreError error{};auto copy=Store::open(unpacked/"song.adi",error);
    check(copy && History(*copy).redo().ok && resolves(*copy,7),"ZIP's redo restores media without access to original files");
    check(read(unpacked/"song.adi").find("TEST_ARCHIVE_AGENT_REQUEST") == std::string::npos,
          "keeping ZIP history does not preserve the private request text");
    const auto defaultZip = f.temp.path()/"default.zip";
    check(f.store->collectAndExport(defaultZip).ok, "default ZIP succeeds with the history-only file missing");
    ZipReader defaultArchive(defaultZip);
    const auto defaultUnpacked = f.temp.path()/"default-unpacked";
    check(defaultArchive.extract(defaultUnpacked), "default ZIP extracts");
    auto current = Store::open(defaultUnpacked/"song.adi", error);
    check(current && !History(*current).canUndo() && !History(*current).canRedo() &&
          current->db().execAndGet("SELECT COUNT(*) FROM media_files").getInt() == 0,
          "default ZIP has no history-only sample or edit to redo");
}
void movingPackageDefaultsToUndo() {
    Fixture song;
    test::TempDirectory library{"collect_export", "portable_history"};
    const auto oldSource = library.path() / "history-only.bin";
    song.addAt(oldSource, "audio only for history", 7);
    check(History(*song.store).undo().ok, "package fixture gives Undo an external source of its own");
    const auto before = digestProject(*song.store).text;
    std::optional<media::CollectionEstimate> size;
    media::ArchiveControl control;
    control.sizePreflight = [&](const auto estimate) { size = estimate; };
    const auto defaultZip = song.temp.path() / "move.zip";
    const auto presentZip = song.temp.path() / "move-present.zip";
    const auto defaultPackage = media::packageSong(song.store->path(), defaultZip, control);
    check(defaultPackage.ok && size && size->files == 1u && size->audioBytes == fs::file_size(oldSource),
          "the default move check measures and includes the history-only audio");
    check(media::packageSong(song.store->path(), presentZip, {}, media::PackageContents::PresentOnly).ok &&
          digestProject(*song.store).text == before, "present-only packaging preserves the source project");
    const auto defaultRoot = song.temp.path() / "default-open";
    const auto presentRoot = song.temp.path() / "present-open";
    check(ZipReader(defaultZip).extract(defaultRoot) && ZipReader(presentZip).extract(presentRoot),
          "both move package scopes unpack into ordinary songs");
    fs::remove(oldSource);
    StoreError openError{};
    auto withHistory = Store::open(defaultRoot / "song.adi", openError);
    auto present = Store::open(presentRoot / "song.adi", openError);
    check(withHistory && History(*withHistory).redo().ok && resolves(*withHistory, 7),
          "the default move package redoes its edit with no access to the original source");
    check(present && !History(*present).canRedo() &&
          present->db().execAndGet("SELECT COUNT(*) FROM media_files").getInt() == 0,
          "the explicit present-only package omits history and history-only media");
}
class PackageGain final : public device::DeviceInstance {
  public:
    const device::DeviceIdentity& identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    void process(const engine::NodeIo& io) noexcept override {
        for (int channel = 0; channel < io.channels; ++channel)
            for (int frame = 0; frame < io.frames; ++frame) {
                const auto index = io.blockOffset + frame;
                io.out[channel][index] = io.in[channel][index] * 0.5f;
            }
    }

  private:
    const device::DeviceIdentity identity_{"vst3", "fixture.package.gain", "Unavailable Package Gain", "", "1.4.0"};
};

void recordPackageTake(Store& store) {
    engine::AudioRecordingSpec spec;
    spec.workFolder = media::projectFolder(store);
    spec.sampleRate = 48000;
    spec.maxFrames = 256;
    spec.ringFrames = 4096;
    spec.targets = {{21, {0}}};
    std::string error;
    engine::AudioInputRecorder recorder;
    if (!recording::configureRecovery(store, spec, error) || !recorder.start(spec, error))
        throw std::runtime_error(error);
    engine::Transport transport;
    transport.locate(0);
    transport.play();
    std::array<float, 256> signal{};
    for (std::size_t frame = 0; frame < signal.size(); ++frame)
        signal[frame] = 0.25f + static_cast<float>(frame % 16u) / 128.0f;
    const float* inputs[]{signal.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 1;
    io.frames = static_cast<std::int32_t>(signal.size());
    std::span<const std::int64_t> accepted;
    {
        audio::CallbackScope mark;
        accepted = recorder.capture(io, transport);
    }
    if (accepted.size() != 1u || accepted.front() != 21)
        throw std::runtime_error("package fixture did not capture the physical input");
    recorder.stop();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::optional<engine::AudioRecordingResult> take;
    while (!(take = recorder.poll(true)) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!take || !take->hasAttachableAudio() || take->frames != signal.size())
        throw std::runtime_error("package fixture did not finalize the native recording");
    const auto staged = recording::stageTake(*take, media::projectFolder(store));
    if (!staged.ok) throw std::runtime_error(staged.error);
    const std::array ids{recording::ClipIds{101, 201, "Native take", "Record and Freeze"}};
    auto edit = recording::prepareStagedCommit(store, staged, ids);
    if (!edit.ok) throw std::runtime_error(edit.error);
    if (!recording::publishStagedTake(edit)) throw std::runtime_error("could not publish the native take");
    const auto committed = recording::commit(store, edit);
    if (!committed.ok) throw std::runtime_error(committed.error);
    const auto cleanup = recording::cleanupStagedTake(edit);
    if (!cleanup.empty()) throw std::runtime_error(cleanup);
}

void movingPackageReopensFrozenRecording() {
    Fixture song;
    song.store->db().exec(
        "UPDATE project SET sample_rate=48000;"
        "INSERT INTO tracks(id,kind,name,index_in_parent,record_armed) "
        "VALUES(21,'audio','Record and Freeze',0,1),(22,'audio','Outside',1,0),(29,'master','Main',2,0);"
        "INSERT INTO mixer_strip(track_id) VALUES(21),(22),(29);"
        "INSERT INTO plugin_refs(id,format,uid,name,version,subtype) "
        "VALUES(1,'vst3','fixture.package.gain','Unavailable Package Gain','1.4.0','effect');"
        "INSERT INTO device_chains(id,track_id) VALUES(1,21);"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Unavailable Package Gain');");
    recordPackageTake(*song.store);
    const auto take = media::mediaRow(song.store->db(), 201);
    const auto takeRel = media::pathFromUtf8(take.at("rel_path").get<std::string>());
    check(takeRel.parent_path() == fs::path("Samples") / "Recorded" && take.at("channels") == 1 &&
          take.at("frames") == 256, "native physical input is published as a managed mono recording");

    test::TempDirectory outside{"collect_export", "clean-machine-source"};
    const auto outsidePath = outside.path() / "outside.wav";
    {
        audio::WavWriter writer(outsidePath, 48000, 1, audio::WavFormat::Pcm16);
        const std::array<float, 8> signal{-0.25f, 0.0f, -0.125f, 0.0f};
        writer.write(signal.data(), static_cast<std::uint32_t>(signal.size()));
        writer.close();
    }
    clip_edit::ImportOptions import;
    import.source = outsidePath;
    import.track = 22;
    import.clipId = 102;
    import.mediaId = 202;
    import.at = {1, 1000000000};
    auto edit = clip_edit::prepareImportAudio(*song.store, import, 48000);
    const auto imported = clip_edit::commitMaterial(*song.store, edit);
    if (!imported.ok) throw std::runtime_error(imported.error);
    const auto linked = media::mediaRow(song.store->db(), 202);
    std::string resolutionError;
    check(fs::equivalent(media::resolveMedia(song.temp.path(), linked, resolutionError), outsidePath),
          "outside clip uses its original WAV in place before packaging");

    constexpr std::uint32_t freezeFrames = 1024, blockFrames = 64;
    render::FreezeCaptureSpec capture;
    capture.tracks = {21};
    capture.endSample = freezeFrames;
    capture.session = {2, 48000, blockFrames};
    int loaderCalls = 0;
    const engine::DeviceLoader installed = [&](const engine::DeviceRequest& request, std::string& error)
        -> std::unique_ptr<device::DeviceInstance> {
        ++loaderCalls;
        auto device = std::make_unique<PackageGain>();
        if (request.ref && request.ref->uid == device->identity().uid) return device;
        error = "unexpected package fixture plug-in";
        return {};
    };
    const auto captured = render::captureFreezeAudio(*song.store, capture, installed);
    if (!captured.ready()) throw std::runtime_error(captured.error());
    auto freezeEdit = freeze::prepareFreeze(*song.store, captured, 0, 300);
    if (!freezeEdit.ready()) throw std::runtime_error(freezeEdit.error());
    const auto frozen = freeze::commitFreeze(*song.store, freezeEdit, 0);
    if (!frozen.ok) throw std::runtime_error(frozen.error);
    const auto renders = freeze::renders(song.store->db());
    if (renders.size() != 1u) throw std::runtime_error("missing kept Freeze render");
    const auto& render = renders.front();
    const auto dryId = render.at("pre_media_id").get<std::int64_t>();
    const auto wetId = render.at("post_media_id").get<std::int64_t>();
    const auto dry = media::mediaRow(song.store->db(), dryId);
    const auto wet = media::mediaRow(song.store->db(), wetId);
    std::array<float, freezeFrames * 2u> expected{};
    std::array<float, freezeFrames * 2u> unaffected{};
    {
        audio::WavReader dryReader(media::resolveMedia(song.temp.path(), dry, resolutionError));
        audio::WavReader wetReader(media::resolveMedia(song.temp.path(), wet, resolutionError));
        check(loaderCalls > 0 && wetReader.channels() == 2 && dryReader.channels() == 2 &&
              wetReader.frames() == freezeFrames && dryReader.frames() == freezeFrames &&
              wetReader.read(expected.data(), freezeFrames) == freezeFrames &&
              dryReader.read(unaffected.data(), freezeFrames) == freezeFrames && expected != unaffected &&
              std::any_of(expected.begin(), expected.end(), [](float sample) { return sample != 0.0f; }),
              "native Freeze keeps a non-silent wet render changed by the specified plug-in");
    }
    std::set<std::string> expectedAudio;
    for (const auto& row : {take, linked, dry, wet})
        expectedAudio.insert(row.at("hash_blake3").get<std::string>());
    check(expectedAudio.size() == 4u, "recording, outside clip and both kept Freeze WAVs have distinct content");

    test::TempDirectory destination{"collect_export", "clean-machine-destination"};
    const auto zip = destination.path() / "moved.zip";
    const auto packaged = media::packageSong(song.store->path(), zip);
    if (!packaged.ok) throw std::runtime_error(packaged.error);
    const auto sourceDb = song.store->path();
    song.store.reset();
    fs::rename(sourceDb, fs::path(sourceDb).replace_extension(".offline"));
    fs::rename(outsidePath, fs::path(outsidePath).replace_extension(".offline"));
    for (const auto& row : {take, dry, wet}) {
        const auto path = song.temp.path() / media::pathFromUtf8(row.at("rel_path").get<std::string>());
        fs::rename(path, fs::path(path).replace_extension(".offline"));
    }
    const auto unpacked = destination.path() / "unpacked";
    fs::create_directory(unpacked);
    ZipReader archive(zip);
    if (!archive.extract(unpacked)) throw std::runtime_error("could not unpack the moved song");
    check(mz_zip_reader_get_num_files(&archive.zip) == 6u,
          "the clean copy carries one song, four native audio files and its manifest");

    const auto manifest = Payload::parse(read(unpacked / "manifest.json"));
    check(manifest.at("project") == "song.adi" && manifest.at("includesUndo") == true,
          "clean package keeps the default Undo scope");
    bool exact = true;
    std::set<std::string> unpackedAudio;
    for (const auto& entry : manifest.at("files")) {
        const auto name = entry.at("path").get<std::string>();
        const auto path = unpacked / media::pathFromUtf8(name);
        const auto hash = media::blake3File(path);
        exact &= hash && entry.at("blake3") == hash.hex && entry.at("bytes") == fs::file_size(path);
        if (name == "song.adi") continue;
        const audio::WavReader wave(path);
        exact &= entry.at("sampleRate") == wave.sampleRate() && entry.at("channels") == wave.channels() &&
                 entry.at("frames") == wave.frames();
        unpackedAudio.insert(hash.hex);
    }
    check(exact && manifest.at("files").size() == 5u && unpackedAudio == expectedAudio,
          "every extracted manifest member has matching bytes and all four audio files retain their native facts");
    const Payload plugin{{"id", "fixture.package.gain"}, {"name", "Unavailable Package Gain"},
                         {"format", "vst3"}, {"version", "1.4.0"}};
    const auto plugins = manifest.value("plugins", Payload::object());
    check(plugins.value("current", Payload::array()) == Payload::array({plugin}) &&
          plugins.value("retainedOnly", Payload(nullptr)) == Payload::array(),
          "the manifest names the unavailable plug-in with its exact identity and saved version");

    const auto unpackedProject = unpacked / "song.adi";
    StoreError storeError{};
    auto opened = Store::open(unpackedProject, storeError, true);
    if (!opened) throw std::runtime_error(toString(storeError));
    check(checkProject(*opened, true).clean() &&
          cli("check " + quote(unpackedProject), destination.path() / "check.log") == 0,
          "both headless check entry points accept the clean copy with original media unavailable");

    engine::Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*opened, {}, capture.session)) throw std::runtime_error(session.error());
    check(session.problems().empty(), "the clean machine needs no plug-in loader for the frozen track");
    session.transport().locate(0);
    session.transport().play();
    const auto wetTap = session.offlineTapOutput(21, engine::Tap::PostFx);
    if (!wetTap || !session.clips()) throw std::runtime_error("missing clean playback endpoint");
    std::array<float, blockFrames> left{}, right{};
    float* outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = static_cast<std::int32_t>(blockFrames);
    bool heard = true;
    for (std::size_t first = 0; first < freezeFrames; first += blockFrames) {
        if (!session.clips()->prime()) throw std::runtime_error("could not prime the frozen track");
        io.streamTimeSamples = static_cast<std::int64_t>(first);
        {
            audio::CallbackScope mark;
            session.process(io);
        }
        heard &= session.graph().currentGraph()->copyNodeOutput(wetTap->node, io);
        for (std::size_t frame = 0; frame < blockFrames; ++frame)
            heard &= left[frame] == expected[(first + frame) * 2u] &&
                     right[frame] == expected[(first + frame) * 2u + 1u];
    }
    check(heard, "clean headless playback hears all kept wet Freeze samples unchanged");
}

void movingPackageIgnoresExpiredSnapshot() {
    Fixture song;
    test::TempDirectory library{"collect_export", "expired_point"};
    const auto obsolete = library.path() / "expired.bin";
    song.addAt(obsolete, "used only by a deleted archived snapshot", 21);
    History history(*song.store);
    const auto point = history.takeSnapshot("Obsolete source", 1, 0);
    check(point.ok, "package fixture stores a named snapshot with the old media");
    OpRequest unlink;
    unlink.opType = "media.unlink";
    unlink.payload = {{"id", 21}};
    check(OpJournal(*song.store).commit(unlink).ok, "the old audio leaves the live pool");
    for (int edit = 0; edit < 6; ++edit) {
        OpRequest rename;
        rename.opType = "project.setName";
        rename.payload = {{"name", "Edit " + std::to_string(edit)}};
        if (!OpJournal(*song.store).commit(rename).ok) throw std::runtime_error("cannot advance package fixture");
    }
    UndoRetentionPolicy budget;
    budget.maxTransactions = 2;
    check(history.setUndoRetentionPolicy(budget).ok, "compaction archives the old named snapshot");
    const auto timeline = history.readTimeline();
    const auto stored = std::find_if(timeline.snapshots.begin(), timeline.snapshots.end(),
                                     [&](const auto& saved) { return saved.id == point.id; });
    check(stored != timeline.snapshots.end() && stored->storedStateHash.has_value(),
          "the expired sample exists only in an archived history image");
    check(history.removeSnapshot(point.id).ok, "the old image loses its last reachable anchor");
    fs::remove(obsolete);
    std::optional<media::PackageSizeEstimate> sizes;
    media::ArchiveControl control;
    control.packagePreflight = [&](auto measured) { sizes = measured; };
    const auto target = song.temp.path() / "reachable.zip";
    const auto result = media::packageSong(song.store->path(), target, control);
    check(result.ok && sizes && sizes->presentOnly.allAvailable && sizes->withUndo.allAvailable &&
          sizes->withUndo.files == 0u && result.warning.find("expired.bin") == std::string::npos,
          "Undo package excludes audio reachable only by a physically retained expired checkpoint");
    if (!result.ok) std::printf("expired snapshot package error: %s\n", result.error.c_str());
}

void movingPackageVerifiesManifest() {
    using media::ArchivePhase;
    Fixture song;
    song.store->db().exec(
        "INSERT INTO tracks(id,kind,name) VALUES(3,'audio','Mix');"
        "INSERT INTO device_chains(id,track_id) VALUES(3,3);"
        "INSERT INTO plugin_refs(id,format,uid,name,version) VALUES(3,'vst3','fixture.effect','Fixture Effect','4.2');"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(3,3,0,3,'Fixture Effect');");
    test::TempDirectory library{"collect_export", "manifest-audio"};
    const auto recording = library.path() / "take.wav";
    {
        audio::WavWriter writer(recording, 44100, 1, audio::WavFormat::Pcm16);
        const std::array<float, 7> samples{0.0f, 0.125f, 0.0f, -0.125f, 0.0f, 0.25f, 0.0f};
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    check(media::importMedia(*song.store, recording, 5, 123).ok, "manifest fixture records one mono WAV");
    const auto target = song.temp.path() / "package.zip";
    const auto unpacked = song.temp.path() / "package-unpacked";
    check(media::packageSong(song.store->path(), target).ok && ZipReader(target).extract(unpacked),
          "verified package extracts into a separate directory");
    const auto manifestText = read(unpacked / "manifest.json");
    const auto manifest = Payload::parse(manifestText, nullptr, false);
    const auto sound = unpacked / "audio" / "take.wav";
    const auto pdf = unpacked / "song.adi";
    if (manifest.is_discarded()) {
        check(false, "package carries a readable manifest");
    } else {
        check(manifest.at("project") == "song.adi" && manifest.at("files").size() == 2u &&
              manifest.at("includesUndo") == true, "manifest declares the database, audio and default Undo scope");
        const auto& entries = manifest.at("files");
        const auto& audioEntry = entries.at(0);
        const auto& projectEntry = entries.at(1);
        check(audioEntry.at("path") == "audio/take.wav" && audioEntry.at("bytes") == fs::file_size(sound) &&
              audioEntry.at("blake3") == media::blake3File(sound).hex && audioEntry.at("sampleRate") == 44100 &&
              audioEntry.at("channels") == 1 && audioEntry.at("frames") == 7,
              "manifest records exact audio bytes, digest and native facts");
        check(projectEntry.at("path") == "song.adi" && projectEntry.at("bytes") == fs::file_size(pdf) &&
              projectEntry.at("blake3") == media::blake3File(pdf).hex, "manifest covers the archived SQLite bytes");
        const auto plugins = manifest.value("plugins", Payload::object());
        const auto currents = plugins.value("current", Payload::array());
        check(currents.size() == 1u && currents.at(0) == Payload{{"id", "fixture.effect"},
              {"name", "Fixture Effect"}, {"format", "vst3"}, {"version", "4.2"}} &&
              plugins.value("retainedOnly", Payload(nullptr)) == Payload::array(),
              "manifest names the exact portable plug-in identity and recorded version");
    }
    StoreError openError{};
    auto reopened = Store::open(pdf, openError, true);
    check(reopened && checkProject(*reopened, true).clean(), "unpacked package passes the ordinary project check");

    const auto refused = song.temp.path() / "rejected.zip";
    bool injected = false;
    media::ArchiveControl control;
    control.progress = [&](media::ArchiveProgress progress) {
        if (progress.phase != ArchivePhase::Publish) return;
        for (const auto& entry : fs::directory_iterator(song.temp.path())) {
            if (!entry.path().filename().string().starts_with(".adi-media-")) continue;
            const auto stage = entry.path();
            const auto root = stage / "project";
            const auto original = root / "audio" / "take.wav";
            auto changed = read(original);
            if (changed.empty()) return;
            changed.back() = static_cast<char>(changed.back() ^ 1);
            const auto replacement = stage / "different";
            write(replacement, changed);
            media::ZipWriter forged(stage / "replacement.zip");
            injected = forged.addFile(root / "song.adi", "song.adi") &&
                       forged.addFile(replacement, "audio/take.wav") &&
                       (!fs::exists(root / "manifest.json") || forged.addFile(root / "manifest.json", "manifest.json")) &&
                       forged.finish();
            if (injected) {
                fs::remove(stage / "archive.zip");
                fs::rename(stage / "replacement.zip", stage / "archive.zip");
            }
            break;
        }
    };
    const auto refusal = media::packageSong(song.store->path(), refused, control);
    check(injected && !refusal.ok && !fs::exists(refused) &&
          refusal.error.find("audio/take.wav") != std::string::npos,
          "package refuses an entry with altered bytes and valid ZIP CRC, and names the entry");
    check(media::blake3File(recording).hex == media::blake3File(sound).hex,
          "verification failure leaves the original external audio unchanged");
}
// On unix SQLite names a project by its resolved path (macOS's temporary folder
// /var/... is a link to /private/var/...) and ".." climbs physical parents. A
// link shallower than its target reproduces that on any unix system: paths
// rebased against the link's spelling climb too few levels. (Windows keeps the
// link's spelling and resolves ".." lexically, so there the link is harmless.)
void linkedOutputFolder() {
    Fixture f;f.add("media/linked.bin","linked bytes",9);
    const auto deep=f.temp.path()/"deep"/"er",shortcut=f.temp.path()/"shortcut";fs::create_directories(deep);
    std::error_code ec;fs::create_directory_symlink(deep,shortcut,ec);
    if(ec){
#if defined(_WIN32)
        std::printf("SKIP folder links unavailable: %s\n",ec.message().c_str());
#else
        std::printf("folder link diagnostic: %s\n",ec.message().c_str());
        check(false,"the test folder takes a directory symlink");
#endif
        return;
    }
    const auto exported=media::collectExport(f.store->path(),shortcut/"linked.zip");
    if(!exported.ok)std::printf("linked export diagnostic: %s\n",exported.error.c_str());
    check(exported.ok && fs::exists(deep/"linked.zip"),"Collect and Export into a folder reached through a symlink");
    check(f.store->saveCopy(shortcut/"Linked.adi").ok,"Save a Copy into a folder reached through a symlink");
    StoreError error{};auto copy=Store::open(shortcut/"Linked.adi",error,true);
    check(copy && resolves(*copy,9),"a copy saved through a symlinked folder resolves its media");
}
void legacy(Fixture& f, bool upgraded, bool badSecond = false) {
    auto& db = f.store->db();
    db.exec("DROP TRIGGER media_never_embedded_insert; DROP TRIGGER media_never_embedded_update; DROP TRIGGER media_blobs_forbidden;");
    for (const std::int64_t id : {10,11}) {
        const auto name = std::to_string(id) + ".wav";
        const auto data = std::string(80000, id == 10 ? 'x' : 'y');
        f.add(name, data, id);
        SQLite::Statement mark(db,"UPDATE media_files SET embedded=?,rel_path=NULL,abs_path_hint=NULL,orig_name='same.wav' WHERE id=?");
        mark.bind(1,id == 10 ? 1 : 0); mark.bind(2,id); mark.exec();
        for (int chunk = 0; chunk < 2; ++chunk) {
            auto part = data.substr(static_cast<std::size_t>(chunk) * 40000,40000);
            if (badSecond && id == 11 && chunk == 1) part.back() = 'z';
            SQLite::Statement insert(db,"INSERT INTO media_blobs VALUES(?,?,?)"); insert.bind(1,id); insert.bind(2,chunk); insert.bind(3,part.data(),static_cast<int>(part.size())); insert.exec();
        }
        fs::remove(f.temp.path() / name);
    }
    // Match the declared old minor, not a modern schema with only its version
    // number lowered: drop every table a later minor added (1.1 added only the
    // triggers, dropped above), so a schema bump cannot leave one behind.
    // Newest first: a later table may reference an earlier one (op_clocks -> op_clients).
    const auto added = adi::tablesAddedAfter(1);
    for (auto t = added.rbegin(); t != added.rend(); ++t) db.exec("DROP TABLE " + *t);
    db.exec(upgraded ? "PRAGMA user_version=1001" : "PRAGMA user_version=1000");
    if (upgraded) db.exec(
        "CREATE TRIGGER media_never_embedded_insert BEFORE INSERT ON media_files WHEN NEW.embedded<>0 BEGIN SELECT RAISE(ABORT,'no embedded'); END;"
        "CREATE TRIGGER media_never_embedded_update BEFORE UPDATE OF embedded ON media_files WHEN NEW.embedded<>0 BEGIN SELECT RAISE(ABORT,'no embedded'); END;"
        "CREATE TRIGGER media_blobs_forbidden BEFORE INSERT ON media_blobs BEGIN SELECT RAISE(ABORT,'no blobs'); END;");
}
bool stageHasPayload(const fs::path& folder) {
    for (const auto& entry : fs::directory_iterator(folder)) {
        if (!entry.path().filename().string().starts_with(".adi-media-")) continue;
        for (const auto& item : fs::recursive_directory_iterator(entry.path())) {
            if (item.is_regular_file()) return true;
        }
    }
    return false;
}
void dualPackageSizeAndPinnedSource() {
    Fixture song;
    test::TempDirectory library{"collect_export", "dual_package"};
    const auto current = library.path() / "current.bin";
    const auto history = library.path() / "history.bin";
    const auto late = library.path() / "late.bin";
    song.addAt(current, "present bytes", 1);
    song.addAt(history, "retained historical bytes", 2);
    OpRequest unlink;
    unlink.opType = "media.unlink";
    unlink.payload = {{"id", 2}};
    check(OpJournal(*song.store).commit(unlink).ok, "dual preflight fixture retains a history-only digest");
    media::PackageSizeEstimate preview;
    const auto previewResult = media::estimateSongPackage(song.store->path(), preview);
    check(previewResult.ok && preview.presentOnly.allAvailable && preview.withUndo.allAvailable &&
          preview.presentOnly.audioBytes == fs::file_size(current) &&
          preview.withUndo.audioBytes == fs::file_size(current) + fs::file_size(history) &&
          !stageHasPayload(song.temp.path()), "a read-only dry run reports both scope sizes without writing a package");
    const auto currentName = media::pathUtf8(fs::weakly_canonical(current));
    const auto oldName = media::pathUtf8(fs::weakly_canonical(history));
    check(preview.presentOnlyOutside.find(currentName) != std::string::npos &&
          preview.presentOnlyOutside.find(oldName) == std::string::npos &&
          previewResult.warning.find(currentName) != std::string::npos &&
          previewResult.warning.find(oldName) != std::string::npos,
          "the dry run names current and Undo-only audio used in place before staging any bytes");
    std::stop_source previewStop;
    previewStop.request_stop();
    const auto cancelledPreview = media::estimateSongPackage(song.store->path(), preview, previewStop.get_token());
    check(!cancelledPreview.ok && cancelledPreview.cancelled &&
          preview.withUndo.audioBytes == fs::file_size(current) + fs::file_size(history),
          "cancelled dry run preserves the previous complete estimate");
    std::optional<media::PackageSizeEstimate> estimate;
    bool payload = true;
    media::ArchiveControl control;
    control.packagePreflight = [&](const auto observed) {
        estimate = observed;
        payload = stageHasPayload(song.temp.path());
        song.addAt(late, "new WAL commit after both totals", 3);
    };
    const auto archive = song.temp.path() / "present.zip";
    const auto packaged = media::packageSong(song.store->path(), archive, control, media::PackageContents::PresentOnly);
    check(estimate && estimate->presentOnly.allAvailable && estimate->withUndo.allAvailable &&
          estimate->presentOnly.files == 1u && estimate->withUndo.files == 2u &&
          estimate->presentOnly.audioBytes == fs::file_size(current) &&
          estimate->withUndo.audioBytes == fs::file_size(current) + fs::file_size(history),
          "one callback reports the exact unique present and retained-history totals");
    check(!payload, "both totals arrive before copying the snapshot or any audio payload");
    const auto unpacked = song.temp.path() / "present";
    StoreError error{};
    auto opened = packaged.ok && ZipReader(archive).extract(unpacked) ?
        Store::open(unpacked / "song.adi", error, true) : nullptr;
    check(opened && opened->db().execAndGet("SELECT count(*) FROM media_files").getInt() == 1 &&
          song.store->db().execAndGet("SELECT count(*) FROM media_files").getInt() == 2 &&
          !History(*opened).canUndo(),
          "selected present-only package uses the snapshot measured before a later live commit");

    fs::remove(history);
    const auto absentPreview = media::estimateSongPackage(song.store->path(), preview);
    check(absentPreview.ok &&
          absentPreview.warning.find(oldName + " (unavailable)") != std::string::npos,
          "the dry run names an unavailable external history source");
    estimate.reset();
    std::stop_source cancel;
    control.stop = cancel.get_token();
    control.packagePreflight = [&](const auto observed) {
        estimate = observed;
        cancel.request_stop();
    };
    const auto rejected = song.temp.path() / "after-missing.zip";
    const auto result = media::packageSong(song.store->path(), rejected, control);
    check(estimate && estimate->presentOnly.allAvailable && estimate->presentOnly.files == 2u &&
          !estimate->withUndo.allAvailable && estimate->withUndo.files == 2u && result.cancelled &&
          !fs::exists(rejected), "missing history affects only its own completeness and can cancel before writes");
}
void legacyPackageSizeBeforeExtraction() {
    Fixture song;
    legacy(song, false);
    // Declared sizes are stale, so the estimate must count actual SQL chunks.
    song.store->db().exec("UPDATE media_files SET size_bytes=1");
    const auto before = digestProject(*song.store).text;
    std::optional<media::PackageSizeEstimate> estimate;
    std::optional<media::CollectionEstimate> selected;
    std::stop_source cancel;
    media::ArchiveControl control;
    control.stop = cancel.get_token();
    bool payload = true;
    control.packagePreflight = [&](const auto observed) { estimate = observed; };
    control.sizePreflight = [&](const auto observed) {
        selected = observed;
        payload = stageHasPayload(song.temp.path());
        cancel.request_stop();
    };
    const auto archive = song.temp.path() / "legacy-size.zip";
    const auto result = media::collectExport(song.store->path(), archive, control);
    check(estimate && selected && estimate->presentOnly.allAvailable && estimate->withUndo.allAvailable &&
          estimate->presentOnly.files == 2u && estimate->withUndo.files == 2u && selected->files == 2u &&
          estimate->presentOnly.audioBytes == 160000u && estimate->withUndo.audioBytes == 160000u &&
          selected->audioBytes == 160000u, "both totals use actual lengths of flagged and unflagged legacy chunks");
    check(result.cancelled && !payload && !fs::exists(archive) && !fs::exists(song.temp.path() / "audio") &&
          digestProject(*song.store).text == before,
          "legacy size cancellation writes no database or extracted media payload and leaves the source unchanged");
}
void extraction(bool upgraded) {
    Fixture f; legacy(f, upgraded);
    fs::create_directory(f.temp.path() / "audio"); write(f.temp.path() / "audio/same.wav", "keep existing");
    const auto original = digestProject(*f.store).text;
    const auto zip = f.temp.path() / "legacy.zip";
    check(media::collectExport(f.store->path(), zip).ok, "collect legacy embedded data without upgrading source");
    check(digestProject(*f.store).text == original, "legacy collection leaves original flags and chunks untouched");
    ZipReader reader(zip); check(reader.extract(f.temp.path() / "unpacked"), "legacy collected ZIP extracts");
    StoreError err; auto unpacked = Store::open(f.temp.path() / "unpacked/song.adi",err,true);
    check(unpacked && checkProject(*unpacked,true).clean(), "legacy collected copy has clean external media");
    const auto extracted = media::extractMedia(*f.store);
    check(extracted.ok, "extract embedded and unflagged chunks on 1.0 or locked 1.1");
    check(f.store->db().execAndGet("SELECT COUNT(*) FROM media_blobs").getInt() == 0, "all blob chunks deleted after extraction");
    check(f.store->db().execAndGet("SELECT SUM(embedded) FROM media_files").getInt() == 0, "embedded flags cleared");
    check(read(f.temp.path() / "audio/same.wav") == "keep existing", "extraction never clobbers existing basename");
    const auto a = media::mediaRow(f.store->db(),10), b = media::mediaRow(f.store->db(),11);
    check(a.at("rel_path") != b.at("rel_path"), "legacy duplicate names receive distinct locations");
    check(checkProject(*f.store,true).clean(), "extracted files hash correctly and project check is clean");
    check(media::extractMedia(*f.store).ok, "extraction is idempotent");
}
void resolution() {
    Fixture f; f.add("external.bin", "resolve", 30);
    const auto row = media::mediaRow(f.store->db(),30);
    fs::create_directory(f.temp.path() / "audio");
    fs::rename(f.temp.path() / "external.bin", f.temp.path() / "audio/external.bin");
    std::string error;
    check(media::resolveMedia(f.temp.path(),row,error) == f.temp.path() / "audio/external.bin", "resolver tries project audio folder after missing relative path");
    auto captured = row; captured["abs_path_hint"] = "invalid-relative-hint";
    if (media::resolveMedia(f.temp.path(),captured,error).empty()) { std::printf("ERROR WAS: %s\n", error.c_str()); check(false, "valid earlier candidate takes precedence over unused hint"); } else check(true, "valid earlier candidate takes precedence over unused hint");
    captured["rel_path"] = nullptr; captured["orig_name"] = "";
    captured["abs_path_hint"] = media::pathUtf8(f.temp.path() / "audio/external.bin");
    check(!media::resolveMedia(f.temp.path(),captured,error).empty(), "absolute hint resolves when relative and basename absent");
    write(f.temp.path() / "external.bin", "wrong contents");
    check(media::resolveMedia(f.temp.path(),row,error).empty() && error.find("hash mismatch") != std::string::npos,
          "existing wrong relative candidate stops before matching audio fallback");
}
void rollbackAndCli() {
    Fixture f; legacy(f, true, true);
    const auto before = digestProject(*f.store).text;
    const auto extracted=media::extractMedia(*f.store);
    check(!extracted.ok, "bad second embedded hash aborts whole extraction");
    check(digestProject(*f.store).text == before, "failed extraction rolls back all row and blob changes");
#if defined(_WIN32)
    check(extracted.warning.empty() && fs::is_empty(f.temp.path() / "audio"), "failed extraction removes first newly published file");
#else
    check(!extracted.warning.empty() && !fs::is_empty(f.temp.path()/"audio"), "failed extraction retains and reports public files on unsupported hosts");
#endif
    check(f.store->db().execAndGet("SELECT COUNT(*) FROM media_blobs").getInt() == 4, "rollback retains original blobs");
    Fixture good; legacy(good, false);
    const auto path = good.store->path(); check(good.store->close(), "close legacy fixture for command"); good.store.reset();
    check(cli("extract-media " + quote(path), good.temp.path() / "extract.log") == 0, "extract-media CLI succeeds on legacy file");
    check(cli("check " + quote(path), good.temp.path() / "check.log") == 0, "extracted legacy file passes CLI check");
    Fixture gap; legacy(gap,false); gap.store->db().exec("DELETE FROM media_blobs WHERE media_id=10 AND chunk_index=0");
    check(!media::extractMedia(*gap.store).ok, "chunk index gap refused");
}
struct ReplacementAbort {
    fs::path folder,target,saved;
    bool invoked=false,replaced=false;
    static void run(sqlite3_context* sql,int argc,sqlite3_value** argv) noexcept {
        auto& self=*static_cast<ReplacementAbort*>(sqlite3_user_data(sql));
        try {
            self.invoked=true;
            if(argc!=1 || sqlite3_value_type(argv[0])!=SQLITE_TEXT)throw std::runtime_error("missing collected path");
            self.target=self.folder/media::pathFromUtf8(reinterpret_cast<const char*>(sqlite3_value_text(argv[0])));
            self.saved=self.folder/"owned-before-replacement.bin";
            fs::rename(self.target,self.saved);
            write(self.target,"later writer's replacement");self.replaced=true;
            sqlite3_result_error(sql,"intentional SQL abort after replacement",-1);
        } catch(const std::exception& error) {sqlite3_result_error(sql,error.what(),-1);}
    }
};
void replacementDuringRollback() {
    for(const bool extracting:{false,true}) {
        Fixture f;
        adi::test::TempDirectory library{"collect_export", "rollback_library"};
        if(extracting)legacy(f,true);else f.addAt(library.path()/"source.bin","original source bytes",10);
        const auto before=digestProject(*f.store).text;
        ReplacementAbort abort;abort.folder=f.temp.path();
        const auto installed=sqlite3_create_function_v2(f.store->db().getHandle(),"replace_and_abort",1,SQLITE_UTF8,
            &abort,&ReplacementAbort::run,nullptr,nullptr,nullptr);
        check(installed==SQLITE_OK,"install deterministic SQL replacement fixture");
        f.store->db().exec("CREATE TEMP TRIGGER replace_before_rollback BEFORE UPDATE OF rel_path ON media_files "
            "WHEN NEW.id=10 BEGIN SELECT replace_and_abort(NEW.rel_path); END");
        bool ok=false;std::string error,warning;
        if(extracting) {const auto result=media::extractMedia(*f.store);ok=result.ok;error=result.error;warning=result.warning;}
        else {const auto result=f.store->collectAllAndSave();ok=result.ok;error=result.error;warning=result.warning;}
        check(!ok && abort.invoked && abort.replaced && error.find("intentional SQL abort after replacement")!=std::string::npos,
            "actual publication is replaced before a forced SQL failure");
        check(digestProject(*f.store).text==before,"replacement-triggered failure rolls back every SQL change");
        check(read(abort.target)=="later writer's replacement","rollback preserves a later writer's replacement at the published pathname");
        check(warning.find("rollback retained or changed public media") != std::string::npos,
              "rollback explicitly reports retained or changed public media");
        check(fs::exists(abort.saved),"rollback does not chase the original file to a different pathname");
        f.store->db().exec("DROP TRIGGER replace_before_rollback");
        check(sqlite3_create_function_v2(f.store->db().getHandle(),"replace_and_abort",1,SQLITE_UTF8,nullptr,nullptr,nullptr,nullptr,nullptr)==SQLITE_OK,
            "remove SQL replacement fixture");
    }
}
void ownedPublicationRemoval() {
    Fixture f;const auto staged=f.temp.path()/"stage",target=f.temp.path()/"published.bin";
    write(staged,"owned bytes");
    const auto published=media::publishFile(staged,target,{},media::PublishPolicy::AtomicOnly);
    check(published.status==media::PublishStatus::published && published.identity.has_value(),"removal fixture has actual published identity");
    if(!published.identity)return;
#if defined(_WIN32)
    auto wrongHigh=*published.identity;wrongHigh.fileHigh^=1;
    check(media::removePublishedFile(target,wrongHigh)==std::errc::state_not_recoverable && read(target)=="owned bytes",
          "rollback rejects an expected identity differing only in the high file half");
    auto wrongVolume=*published.identity;wrongVolume.volume^=0x100000000ULL;
    check(media::removePublishedFile(target,wrongVolume)==std::errc::state_not_recoverable && read(target)=="owned bytes",
          "rollback rejects an expected identity differing only in upper volume bits");
    {std::ifstream reader(target,std::ios::binary);
        check(reader.good() && media::removePublishedFile(target,*published.identity) && read(target)=="owned bytes",
              "busy publication is retained instead of falling back to pathname deletion");}
    check(!media::removePublishedFile(target,*published.identity) && !fs::exists(target),"exclusive DELETE handle removes the expected publication");
    check(!media::removePublishedFile(target,*published.identity),"already absent publication is clean");
#else
    check(media::removePublishedFile(target,*published.identity)==std::errc::operation_not_supported && read(target)=="owned bytes",
          "unsupported host retains public media rather than unsafe check-then-unlink");
    fs::remove(target);
#endif
    write(target,"another object");
    check(media::removePublishedFile(target,*published.identity) && read(target)=="another object", "different object at the published path survives");
    fs::remove(target);fs::create_directory(target);write(target/"keep","directory content");
    check(media::removePublishedFile(target,*published.identity) && read(target/"keep")=="directory content","directory replacement and its contents survive");
    fs::remove(target/"keep");fs::remove(target);
    const auto linked=f.temp.path()/"linked.bin";write(linked,"symlink target bytes");std::error_code linkError;
    fs::create_symlink(linked,target,linkError);
    if(linkError) {
#if defined(_WIN32)
        std::printf("SKIP rollback symlink fixture unavailable: %s\n",linkError.message().c_str());
#else
        check(false,"symlink fixture is available");
#endif
    } else {
        check(media::removePublishedFile(target,*published.identity) && fs::is_symlink(fs::symlink_status(target)) && read(linked)=="symlink target bytes",
              "symbolic link replacement and its referent survive");
        fs::remove(target);
    }
    write(staged,"hard-link bytes");
    const auto hard=media::publishFile(staged,target,{},media::PublishPolicy::AtomicOnly);
    check(hard.status==media::PublishStatus::published && hard.identity.has_value(),"hard-link rollback fixture publishes");
    if(hard.identity) {
        const auto alias=f.temp.path()/"alias.bin";fs::create_hard_link(target,alias);
#if defined(_WIN32)
        check(!media::removePublishedFile(target,*hard.identity) && !fs::exists(target) && read(alias)=="hard-link bytes",
              "handle deletion removes only the opened link and preserves another link");
#else
        check(media::removePublishedFile(target,*hard.identity) && read(target)=="hard-link bytes" && read(alias)=="hard-link bytes",
              "unsupported rollback preserves both hard links");
#endif
    }
}
void documentRollbackWarning() {
    Fixture f;
    adi::test::TempDirectory library{"collect_export", "document_library"};
    f.addAt(library.path()/"source.bin","document source bytes",10);
    f.store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(9,'master','Main')");
    const auto before=digestProject(*f.store).text;
    check(f.store->close(),"close collection document fixture");f.store.reset();
    std::string error;auto document=ui::ProjectDocument::open(f.temp.path()/"song.adi",false,{},error);
    check(document!=nullptr,"open real collection document");if(!document)return;
    ReplacementAbort abort;abort.folder=f.temp.path();
    auto& db=document->store().db();
    check(sqlite3_create_function_v2(db.getHandle(),"replace_and_abort",1,SQLITE_UTF8,&abort,
        &ReplacementAbort::run,nullptr,nullptr,nullptr)==SQLITE_OK,"install document replacement fixture");
    db.exec("CREATE TEMP TRIGGER replace_before_rollback BEFORE UPDATE OF rel_path ON media_files "
        "WHEN NEW.id=10 BEGIN SELECT replace_and_abort(NEW.rel_path); END");
    check(!document->collectAllAndSave() && abort.replaced,"document reports real failed collection");
    check(document->warning().find("rollback retained or changed public media") != std::string::npos &&
          document->error().find(document->warning())!=std::string::npos,
          "document failure text exposes the retained-media warning consumed by the window");
    check(read(abort.target)=="later writer's replacement" && digestProject(document->store()).text==before,
          "document failure preserves replacement and project rows");
    db.exec("DROP TRIGGER replace_before_rollback");
    check(sqlite3_create_function_v2(db.getHandle(),"replace_and_abort",1,SQLITE_UTF8,nullptr,nullptr,nullptr,nullptr,nullptr)==SQLITE_OK,
          "remove document SQL replacement fixture");
}
void documentPackageBinding() {
    test::TempDirectory folder{"collect_export", "document_package"};
    const auto project = folder.path() / "Song.adi";
    std::string error;
    auto document = ui::ProjectDocument::open(project, true, {}, error);
    if (!document) throw std::runtime_error(error);
    ui::ProjectDocument::ExportJob job;
    const auto output = folder.path() / "song.zip";
    check(document->prepareSongPackage(output, job), "document prepares the song move through its worker");
    const auto finished = ui::ProjectDocument::runCollectAndExport(job);
    const auto unpacked = folder.path() / "unpacked";
    const bool extracted = finished.ok && ZipReader(output).extract(unpacked);
    const auto manifest = Payload::parse(read(unpacked / "manifest.json"), nullptr, false);
    check(extracted && !manifest.is_discarded() && manifest.at("includesUndo") == true,
          "the document worker produces a verified package with Undo by default");

    const auto rejected = folder.path() / "rejected.zip";
    check(document->prepareSongPackage(rejected, job, media::PackageContents::PresentOnly),
          "document can prepare a present-state-only move");
    document.reset();
    const auto original = folder.path() / "Original.adi";
    fs::rename(project, original);
    StoreError openError{};
    auto replacement = Store::create(project, openError);
    if (!replacement) throw std::runtime_error(toString(openError));
    const auto refusal = ui::ProjectDocument::runCollectAndExport(job);
    check(!refusal.ok && refusal.error.find("replaced") != std::string::npos &&
          !fs::exists(rejected) && fs::exists(original), "queued move cannot package a replacement native song at the same path");
}
}
int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        publication(); collection(); moveNamesFilesUsedInPlace(); moveReportsPhysicalOutsideLocation();
        archiveEstimatesMediaBeforeCopying();
        moveReportsOutsideHistoryForOwnedBytes(); collectionCancellation(); collectTakeLaneMedia(); collectActiveAndHistory();
        collectKeepsOwnedMedia(); collectReusesOwnedHistoryLocation(); collectRevalidatesOwnedMedia();
        collectEnrolsOnlyNewOwnedMedia();
        collectionRefusals(); collectRelink();
        exportHistory(); movingPackageDefaultsToUndo(); movingPackageIgnoresExpiredSnapshot();
        movingPackageVerifiesManifest(); movingPackageReopensFrozenRecording();
        linkedOutputFolder();
        dualPackageSizeAndPinnedSource(); legacyPackageSizeBeforeExtraction(); extraction(false); extraction(true); resolution(); rollbackAndCli();
        replacementDuringRollback(); ownedPublicationRemoval(); documentRollbackWarning(); documentPackageBinding();
    }
    catch (const std::exception& e) { check(false, e.what()); }
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
