// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/store.hpp"
#include "adi/project_backup.hpp"
#include "adi/render/queue.hpp"
#include "adi/library_transfer.hpp"
#include "adi/ops.hpp"
#include "adi/history.hpp"
#include "adi/history_compaction.hpp"
#include "adi/digest.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/applied_batches.hpp"
#include "adi/engine/session.hpp"
#include "adi/check.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <array>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <cstdio>
#include <fstream>
#include <future>
#include <iterator>
#include <map>

namespace {
using namespace adi;
namespace fs=std::filesystem;
int checks=0,failures=0;
void check(bool good,const char* name){++checks;if(!good){++failures;std::printf("FAIL: %s\n",name);}}
struct Fixture {
    test::TempDirectory temp{"project_files","source"};
    std::unique_ptr<Store> store;
    fs::path source,folder;
    explicit Fixture(const fs::path& sample = "audio/tone.wav", bool untitled = false) {
        folder=temp.path()/"original";fs::create_directories((folder/sample).parent_path());
        source=folder/(untitled ? "original.adi" : "Source.adi");StoreError error{};store=Store::createEmpty(source,error);
        if(!store)throw std::runtime_error("create fixture");
        store->db().exec("INSERT INTO project(id,name) VALUES(1,'Original');"
            "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Audio'),(9,'master','Main');");
        {audio::WavWriter wave(folder/sample,48000,1,audio::WavFormat::Float32);
            std::array<float,512> samples{};samples.fill(0.25f);wave.write(samples.data(),512);}
        OpRequest capture;const auto prepared=media::prepareImport(*store,sample,10,1,capture);
        if(!prepared.ok)throw std::runtime_error(prepared.error);
        OpRequest clip;clip.opType="clip.create";clip.payload={{"id",5},{"track",1},{"kind","audio"},{"pos",0},{"length",5765760}};
        OpRequest attach;attach.opType="clip.attachAudio";attach.payload={{"id",5},{"media",10},{"frames",512}};
        if(!OpJournal(*store).commit(std::vector<OpRequest>{capture,clip,attach}).ok)throw std::runtime_error("import fixture");
    }
    fs::path target(const char* directory,const fs::path& name="Copy.adi") {
        const auto parent=temp.path()/directory;fs::create_directories(parent);return parent/name;
    }
};
std::string historyBytes(Store& s) {
    std::string bytes;SQLite::Statement q(s.db(),"SELECT hex(payload),hex(inverse) FROM ops ORDER BY seq");
    while(q.executeStep())bytes+=q.getColumn(0).getString()+q.getColumn(1).getString();
    return bytes;
}
bool resolves(Store& s) {
    std::string error;return media::resolveMedia(media::projectFolder(s),media::mediaRow(s.db(),10),error).is_absolute();
}
void projectTemplates() {
    Fixture f;
    const auto path = f.target("Templates", "Recording.adi");
    const auto history = historyBytes(*f.store);
    const auto flagged = [](Store& song) {
        return song.db().execAndGet("SELECT count(*) FROM adi_meta WHERE key='project_template' AND value='1'").getInt() == 1;
    };
    const auto uuid = [](Store& song) {
        return song.db().execAndGet("SELECT value FROM adi_meta WHERE key='project_uuid'").getString();
    };
    const auto saved = f.store->saveCopy(path, StoreFileCollision::Fail, StoreCopyPolicy::projectTemplate);
    StoreError status{};
    auto source = Store::open(path, status, true);
    check(saved.ok && source && flagged(*source), "SC-161: Save as Template marks the published copy");
    if (!source) return;
    check(!flagged(*f.store) && historyBytes(*f.store) == history && f.store->path() == f.source &&
          uuid(*source) != uuid(*f.store) && resolves(*source), "SC-161: original history stays put and template media resolves");
    std::unique_ptr<Store> song;
    check(source->createFromTemplate(f.target("New"), song).ok && song && !flagged(*song) &&
          uuid(*song) != uuid(*source) && song->db().execAndGet("SELECT name FROM project").getString() == "Untitled" &&
          !History(*song).canUndo() && resolves(*song), "SC-161: the new song owns its identity and Undo origin");
}
void untitledTemplateMedia() {
    for (const auto* sample : {"Samples/Recorded/Take.wav", "freeze-cache.wav"}) {
        Fixture f(sample, true);
        const auto path = f.target("Templates", "Default Set.adi");
        const auto saved = f.store->saveCopy(path, StoreFileCollision::Fail, StoreCopyPolicy::projectTemplate);
        check(saved.ok && resolves(*f.store), "saving a template leaves the original audio in place");
        const auto first = f.store->saveUntitledAs(f.target("Songs", "Song.adi"));
        f.store->finishUntitledSave();
        check(first.ok && resolves(*f.store) && !fs::exists(f.folder), "first save retires the temporary project");
        StoreError error{};
        auto source = Store::open(path, error, true);
        check(source && resolves(*source), "the template retains audio after the first save");
        std::unique_ptr<Store> song;
        check(source && source->createFromTemplate(f.target("Fresh"), song).ok && song && resolves(*song),
              "starting a song from that template still plays its audio");
    }
}
void exportFileOperations() {
    Fixture fixture;
    const auto project = fixture.source;
    fixture.store.reset();
    std::string error;
    auto document = ui::ProjectDocument::open(project, false, {}, error);
    check(document != nullptr, "export file gate: open a file-backed document");
    if (!document) return;
    auto& store = document->store();
    constexpr std::int64_t stamp = 1'800'000'000'000'000;
    const auto refused = [](const StoreFileResult& result) {
        if (!result.ok && result.error.find("export") == std::string::npos)
            std::printf("unexpected refusal: %s\n", result.error.c_str());
        return !result.ok && result.error.find("export") != std::string::npos;
    };
    const auto syncTarget = fixture.target("sync");
    const auto stagedTarget = fixture.target("staged");
    const auto pinnedTarget = fixture.target("pinned");
    const auto readerTarget = fixture.target("second-connection");
    const auto sessionTarget = fixture.target("session");
    StoreFileSave pinned;
    check(store.prepareFileSave(pinnedTarget, StoreSaveKind::copy, pinned).ok,
          "export file gate: pin a copy without starting its worker");
    if (!document->beginExport() || !document->exportReady()) {
        check(false, ("export file gate: begin a stopped export. " + document->error()).c_str());
        return;
    }
    check(refused(store.saveCopy(syncTarget)) && !fs::exists(syncTarget),
          "export file gate: direct Save a Copy refuses before publishing");
    check(refused(store.saveSessionCopy(sessionTarget)) && !fs::exists(sessionTarget),
          "export file gate: direct session copy refuses before publishing");
    StoreFileSave staged;
    check(refused(store.prepareFileSave(stagedTarget, StoreSaveKind::copy, staged)) && !fs::exists(stagedTarget),
          "export file gate: low-level copy preparation refuses");
    const auto writePinned = std::async(std::launch::async, [&] { return pinned.write(); }).get();
    check(refused(writePinned) && !fs::exists(pinnedTarget),
          "export file gate: a pinned copy cannot write while exporting");
    backup::Job stagedBackup;
    const auto folder = backup::directoryFor(project);
    check(refused(backup::prepare(store, stamp, stagedBackup)) && stagedBackup.path.empty() && !fs::exists(folder),
          "export file gate: queued backup refuses before creating its folder");
    const auto directBackup = std::async(std::launch::async, [=] { return Store::writeProjectBackup(project, stamp); }).get();
    check(refused(directBackup) && !fs::exists(folder),
          "export file gate: path-only backup refuses before creating its folder");
    auto alias = project.parent_path() / "." / project.filename();
    StoreError readerError{};
    auto reader = Store::open(alias, readerError, true);
    check(reader && refused(reader->saveCopy(readerTarget)) && !fs::exists(readerTarget),
          "export file gate: an independently opened reader cannot copy the same project");
    std::error_code linkError;
    const auto hardLink = project.parent_path() / "Same project.adi";
    fs::create_hard_link(project, hardLink, linkError);
    if (!linkError) alias = hardLink;
    const auto writeBackup = std::async(std::launch::async, [=] { return Store::writeProjectBackup(alias, stamp); }).get();
    check(refused(writeBackup) && Store::projectBackups(project).empty() && !fs::exists(folder),
          "export file gate: path-only backup rejects an alias of the exporting database");
    const auto unrelatedPath = project.parent_path() / "Unrelated.adi";
    auto unrelated = Store::create(unrelatedPath, readerError);
    check(unrelated && unrelated->saveCopy(fixture.target("unrelated")).ok,
          "export file gate: a different database can concurrently save a copy");
    document->endExport();
    if (!writePinned.ok)
        check(pinned.write().ok && fs::exists(pinnedTarget), "export file gate: the pinned copy retries after export");
    const auto resumedTarget = fixture.target("resumed");
    check(store.saveCopy(resumedTarget).ok && fs::exists(resumedTarget), "export file gate: copies resume after export");
    check(Store::writeProjectBackup(project, stamp + 1).ok, "export file gate: path-only backup resumes after export");
    backup::Job resumedBackup;
    check(backup::prepare(store, stamp + 2, resumedBackup).ok && backup::write(resumedBackup).file.ok,
          "export file gate: queued backup preparation and writing resume after export");

    StoreFileSave writing;
    const auto writingTarget = fixture.target("writing");
    const bool prepared = store.prepareFileSave(writingTarget, StoreSaveKind::copy, writing).ok;
    check(prepared, "export file gate: prepare a copy that will overlap admission");
    if (!prepared) return;
    std::promise<void> reached, release;
    auto reachedWorker = reached.get_future();
    auto releaseWorker = release.get_future();
    auto worker = std::async(std::launch::async, [&] {
        bool held = false;
        return writing.write({}, [&](StoreSaveProgress progress) {
            if (!held && progress.phase == StoreSavePhase::copying) {
                held = true;
                reached.set_value();
                releaseWorker.wait_for(std::chrono::seconds(8));
            }
        });
    });
    const bool writingActive = reachedWorker.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const bool exportAdmitted = writingActive && document->beginExport();
    if (exportAdmitted) document->endExport();
    release.set_value();
    const auto written = worker.get();
    check(writingActive && !exportAdmitted && document->error().find("save") != std::string::npos,
          "export file gate: an already writing low-level copy prevents export admission");
    check(written.ok && document->beginExport(), "export file gate: a completed worker releases its admission");
    document.reset();
    check(Store::writeProjectBackup(project, stamp + 3).ok, "export file gate: closing the Store releases admission");
}
void projectBackups() {
    Fixture fixture;
    auto &db = fixture.store->db();
    db.exec("UPDATE project SET name='Latest committed edit' WHERE id=1;"
            "INSERT OR REPLACE INTO adi_meta VALUES('project_uuid','first-project');"
            "INSERT INTO session_lock VALUES(1,'fixture',7,'test',1,1)");
    constexpr std::int64_t later = 1'800'000'000'000'000;
    constexpr std::int64_t earlier = later - 3'600'000'000;
    const auto write = [&](const fs::path &project, std::int64_t utc) {
        return std::async(std::launch::async, [project, utc] {
            return Store::writeProjectBackup(project, utc);
        }).get();
    };
    const auto initial = write(fixture.source, later);
    check(initial.ok, "SC-157: an open project's committed database backs up on a worker");
    if (!initial.ok) {
        std::printf("backup: %s\n", initial.error.c_str());
        return;
    }
    check(write(fixture.source, earlier).ok && write(fixture.source, later).ok,
          "SC-157: a backwards or repeated wall-clock reading publishes distinct backups");

    const auto sibling = fixture.source.parent_path() / "Source Two.adi";
    check(fixture.store->saveCopy(sibling).ok && write(sibling, later).ok,
          "SC-157: a second project can use the same Backup folder");
    const auto backups = Store::projectBackups(fixture.source);
    check(backups.size() == 3 && backups[0].createdUtc == later && backups[1].createdUtc == later &&
          backups[2].createdUtc == earlier && backups[0].path != backups[1].path &&
          Store::projectBackups(sibling).size() == 1,
          "SC-157: the list sorts by UTC when edits tie and matches the exact source project");
    if (backups.size() != 3) return;
    const auto &retired = backups.back();
    check(retired.leaseForTrash() != nullptr, "SC-157: the verified closed backup can be rotated");
    auto sidecar = retired.path;
    sidecar += "-shm";
    std::ofstream(sidecar) << "recovery data";
    check(!retired.leaseForTrash(), "SC-157: preserve a backup with an unexpected SQLite sidecar");
    fs::remove(sidecar);
    const auto originalBackup = retired.path.parent_path() / "previous-backup.tmp";
    fs::rename(retired.path, originalBackup);
    fs::copy_file(backups.front().path, retired.path);
    check(!retired.leaseForTrash(), "SC-157: preserve a replacement at a previously scanned backup path");
    fs::remove(retired.path);
    fs::rename(originalBackup, retired.path);
    check(db.execAndGet("SELECT count(*) FROM session_lock").getInt() == 1,
          "SC-157: creating a backup leaves the live session lock alone");

    StoreError error{};
    auto saved = Store::open(backups.front().path, error, true);
    check(saved && saved->db().execAndGet("SELECT name FROM project").getString() == "Latest committed edit" &&
          saved->db().execAndGet("SELECT count(*) FROM session_lock").getInt() == 0 &&
          saved->db().execAndGet("SELECT count(*) FROM ops").getInt() == 3 && resolves(*saved),
          "SC-157: backup contains committed work and keeps history and media without the session lock");
    saved.reset();
    check(!Store::writeProjectBackup(backups.front().path, later + 1).ok,
          "SC-157: a marked backup cannot produce another level of backups");

    std::stop_source cancelled;
    cancelled.request_stop();
    check(!Store::writeProjectBackup(fixture.source, later + 1, cancelled.get_token()).ok &&
          Store::projectBackups(fixture.source).size() == backups.size(),
          "SC-157: cancelled backup leaves no partially published file");

    fixture.store.reset();
    fs::resize_file(fixture.source, 1024);
    check(!Store::open(fixture.source, error, true), "SC-157: a truncated original cannot open");
    fs::path recovered;
    const auto wrongProject = Store::restoreProjectBackup(sibling, backups.front().path, recovered);
    check(!wrongProject.ok && recovered.empty(), "SC-157: recovery refuses a different project's backup");
    const auto restored = Store::restoreProjectBackup(fixture.source, backups.front().path, recovered);
    auto reopened = restored.ok ? Store::open(recovered, error, true) : nullptr;
    check(reopened && fs::file_size(fixture.source) == 1024 && fs::exists(backups.front().path) &&
          reopened->db().execAndGet("SELECT name FROM project").getString() == "Latest committed edit" &&
          reopened->db().execAndGet("SELECT count(*) FROM adi_meta WHERE key='backup_origin'").getInt() == 0 &&
          resolves(*reopened),
          "SC-157: restore opens a new playable project and keeps the damaged original and backup");
    fs::path another;
    check(Store::restoreProjectBackup(fixture.source, backups.front().path, another).ok &&
          another != recovered && fs::exists(recovered),
          "SC-157: recovering again never replaces the prior recovery");
    const auto fallback = fixture.temp.path() / "writable-projects";
    fs::create_directory(fallback);
    fs::path alternate;
    const auto fallbackResult = Store::restoreProjectBackup(fixture.source, backups.front().path, alternate, {}, fallback);
    auto alternateProject = fallbackResult.ok ? Store::open(alternate, error) : nullptr;
    check(alternateProject && alternate.parent_path() == fs::canonical(fallback) && resolves(*alternateProject),
          "SC-157: recovery into a separate writable Projects folder rebases the referenced media");
    check(Store::projectBackups(fixture.source, true).empty(),
          "SC-157: an unreadable original permits recovery and never automatic rotation");
    fs::remove(fixture.source);
    auto replacement = Store::createNewProject(fixture.source, error);
    if (!replacement) {
        check(false, "SC-157: create a different project at the original path");
        return;
    }
    replacement->db().exec("INSERT OR REPLACE INTO adi_meta VALUES('project_uuid','replacement-project')");
    fs::path refusedRecovery;
    check(Store::projectBackups(fixture.source).empty() &&
              !Store::restoreProjectBackup(fixture.source, backups.front().path, refusedRecovery).ok,
          "SC-157: a same-name replacement cannot select or rotate the previous song's backups");
}

// The regular suite uses its normal scratch folder. To exercise the Windows mapping,
// set TEMP and TMP to an empty mapped folder and run with --mapped-backup-only.
void backupWithProjectAudio(bool requireMapping) {
    Fixture fixture;
    const auto song = fixture.source;
    const auto sample = fixture.folder / "audio" / "tone.wav";
    if (requireMapping && (!media::isProjectNetworkLocation(fixture.folder) ||
                           fixture.folder.root_name().native().size() != 2))
        throw std::runtime_error("SC-1106 needs a mapped drive for the temporary folder");
    fixture.store.reset();
    fs::path written;
    const auto result = Store::writeProjectBackup(song, 1'800'000'000'000'000, {}, &written);
    check(result.ok, "SC-1106: write a backup with a project-local recording");
    if (!result.ok) {
        std::printf("Backup refused: %s\n", result.error.c_str());
        return;
    }
    const auto listed = Store::projectBackups(song);
    check(listed.size() == 1 && fs::equivalent(written, listed.front().path),
          "SC-1106: the backup offered by Restore is the one just written");
    if (listed.size() != 1) return;
    StoreError error{};
    const auto usesRecording = [&](const fs::path& file) {
        auto opened = Store::open(file, error, true);
        if (!opened) return false;
        std::string why;
        const auto path = media::resolveMedia(media::projectFolder(*opened), media::mediaRow(opened->db(), 10), why);
        return !path.empty() && fs::equivalent(path, sample);
    };
    check(usesRecording(listed.front().path), "SC-1106: the listed backup reaches the same recording");
    fs::path recovered;
    check(Store::restoreProjectBackup(song, listed.front().path, recovered).ok && usesRecording(recovered),
          "SC-1106: restoring beside the song keeps the original audio reachable");
}

void backupFolderSpelling() {
    Fixture fixture;
    const auto lower = fixture.folder / "backup";
    fs::create_directory(lower);
    const auto written = Store::writeProjectBackup(fixture.source, 1'800'000'000'000'000);
    const auto backups = Store::projectBackups(fixture.source);
    check(written.ok && backups.size() == 1, "SC-157: write and list a backup with a lowercase folder present");
    if (!written.ok || backups.size() != 1) return;
    fixture.store.reset();

    // On a case-insensitive volume, select the actual lowercase spelling. On a case-sensitive
    // volume, the distinct capitalized directory is the correct one.
    const auto& listed = backups.front().path;
    const auto backup = fs::equivalent(lower, listed.parent_path()) ? lower / listed.filename() : listed;
    fs::path recovered;
    const auto restored = Store::restoreProjectBackup(fixture.source, backup, recovered);
    check(restored.ok && fs::is_regular_file(recovered), "SC-157: restore from the same backup directory under its actual spelling");
#if !defined(_WIN32)
    const auto moved = fixture.folder / "Moved Backup";
    fs::rename(listed.parent_path(), moved);
    fs::create_directory_symlink(moved, listed.parent_path());
    check(!Store::restoreProjectBackup(fixture.source, backup, recovered).ok && recovered.empty() &&
              fs::is_regular_file(moved / listed.filename()),
          "SC-157: preserve the backup when a directory symlink replaces its required parent");
#endif
}

backup::Result makeTimedBackup(Store& store, std::int64_t utcMicros) {
    backup::Job job;
    const auto prepared = backup::prepare(store, utcMicros, job);
    if (!prepared.ok) throw std::runtime_error(prepared.error);
    auto saved = backup::write(job);
    if (!saved.file.ok) throw std::runtime_error(saved.file.error);
    return saved;
}

void backupsSucceedOnPreEpochClock() {
    Fixture fixture;
    auto& store = *fixture.store;
    constexpr std::int64_t twoHoursBeforeEpoch = -7'200'000'000;
    constexpr std::int64_t oneMicroBeforeEpoch = -1;

    backup::Job job;
    const auto prepared = backup::prepare(store, twoHoursBeforeEpoch, job);
    check(prepared.ok, "pre-epoch clock: local backup preparation accepts a negative timestamp");
    const auto first = prepared.ok ? backup::write(job) : backup::Result{};
    check(first.file.ok && fs::is_regular_file(first.path) &&
              media::pathUtf8(first.path.filename()).find("1969-12-31_22-00-00.000000Z") != std::string::npos,
          "pre-epoch clock: local automatic backup writes a valid 1969 timestamped copy");

    fs::path syncedPath;
    const auto synced = Store::writeProjectBackup(fixture.source, oneMicroBeforeEpoch, {}, &syncedPath);
    check(synced.ok && fs::is_regular_file(syncedPath) &&
              media::pathUtf8(syncedPath.filename()).find("1969-12-31_23-59-59.999999Z") != std::string::npos,
          "pre-epoch clock: synced project backup writes a valid 1969 timestamped copy");

    const auto listed = Store::projectBackups(fixture.source, true);
    check(listed.size() == 2 && listed[0].createdUtc == oneMicroBeforeEpoch &&
              listed[1].createdUtc == twoHoursBeforeEpoch,
          "pre-epoch clock: projectBackups lists and orders pre-1970 backups");

    constexpr std::int64_t yearOne = -62'135'596'800'000'000;
    fs::path earliest;
    check(!Store::writeProjectBackup(fixture.source, yearOne - 1, {}, &earliest).ok &&
              Store::writeProjectBackup(fixture.source, yearOne, {}, &earliest).ok &&
              media::pathUtf8(earliest.filename()).find("0001-01-01_00-00-00.000000Z") != std::string::npos,
          "pre-epoch clock: the supported calendar starts at year one");

    fs::path restored;
    check(first.file.ok && Store::restoreProjectBackup(fixture.source, first.path, restored).ok && fs::is_regular_file(restored),
          "pre-epoch clock: a pre-1970 backup restores cleanly");
}

void automaticProjectBackups() {
    Fixture fixture;
    auto& store = *fixture.store;
    constexpr std::int64_t stamp = 1795737600000000;
    store.db().exec("INSERT INTO session_lock VALUES(1,'test',42,'test',10,11)");

    backup::Job firstJob;
    const auto prepared = backup::prepare(store, stamp, firstJob);
    check(prepared.ok, "prepare a project backup beside the original");
    if (!prepared.ok) return;
    OpRequest edit;
    edit.opType = "project.setName";
    edit.payload = {{"name", "Edited after backup was prepared"}};
    check(OpJournal(store).commit(edit).ok, "continue editing while the backup snapshot is pinned");
    const auto first = std::async(std::launch::async, [&] { return backup::write(firstJob); }).get();
    check(first.file.ok && first.path.parent_path() == backup::directoryFor(fixture.source) &&
              first.expired.empty(),
          "publish a version in the song's Backup folder without rotating anything");
    if (!first.file.ok) return;

    StoreError error{};
    {
        auto saved = Store::open(first.path, error, true);
        check(saved && backup::isBackup(*saved) && resolves(*saved) &&
                  saved->db().execAndGet("SELECT name FROM project").getString() == "Original" &&
                  saved->db().execAndGet("SELECT count(*) FROM ops").getInt() == 3,
              "the pinned backup includes current WAL, media paths and history at the chosen revision");
        check(saved && saved->db().execAndGet("SELECT count(*) FROM session_lock").getInt() == 0 &&
                  store.db().execAndGet("SELECT count(*) FROM session_lock").getInt() == 1,
              "the backup clears only its own copy of the session lock");
        backup::Job nested;
        check(saved && !backup::prepare(*saved, stamp, nested).ok &&
                  !fs::exists(first.path.parent_path() / "Backup"),
              "an open backup cannot create nested backups");
    }

    const auto second = makeTimedBackup(store, stamp);
    check(second.path != first.path && fs::is_regular_file(first.path),
          "a repeated timestamp creates a distinct backup without replacing the earlier one");

    auto neighbor = Store::create(fixture.folder / "Source-Two.adi", error);
    check(neighbor != nullptr, "create a neighboring project in a shared legacy folder");
    if (!neighbor) return;
    const auto other = makeTimedBackup(*neighbor, stamp - 1);
    const auto unmarked = first.path.parent_path() / "Unmarked.adi";
    check(store.saveCopy(unmarked).ok, "put an unrelated ADI file in the Backup folder");
    const auto malformed = first.path.parent_path() / "Source [1970-01-01 000000.000000Z].adi";
    { std::ofstream file(malformed); file << "damaged"; }

    for (std::int64_t offset = 1; offset <= 8; ++offset)
        check(makeTimedBackup(store, stamp + offset).expired.empty(), "retain ten backups without rotating one");
    const auto rotated = makeTimedBackup(store, stamp + 9);
    check(rotated.expired.size() == 1 && rotated.expired.front().path == first.path &&
              rotated.expired.front().leaseForTrash() && fs::exists(first.path) &&
              fs::exists(second.path) && fs::exists(other.path) && fs::exists(unmarked) && fs::exists(malformed),
          "offer only the oldest owned version for trash, preserving equally stamped, unrelated and corrupt files");

    if (!rotated.expired.empty()) {
        auto reader = Store::open(first.path, error, true);
        check(reader && !rotated.expired.front().leaseForTrash(),
              "rotation skips a backup that is already open for recovery");
        reader.reset();
        const auto lease = rotated.expired.front().leaseForTrash();
        check(lease && !Store::open(first.path, error, true),
              "a backup cannot open while rotation holds its lease");
    }

    {
        backup::Job conflict;
        check(backup::prepare(store, stamp + 10, conflict).ok, "prepare a backup before a concurrent name collision");
        if (!conflict.path.empty()) {
            { std::ofstream file(conflict.path); file << "another process"; }
            const auto refused = backup::write(conflict);
            std::ifstream untouched(conflict.path);
            std::string contents;
            std::getline(untouched, contents);
            check(!refused.file.ok && refused.expired.empty() && contents == "another process",
                  "a destination created during backup is neither overwritten nor rotated");
        }
    }

    const auto missing = fixture.folder / "Moved.adi";
    fixture.store.reset();
    fs::rename(fixture.source, missing);
    const auto recoveredPath = fixture.target("recovered", "Recovered.adi");
    check(backup::recover(first.path, recoveredPath).ok && !fs::exists(fixture.source),
          "restore a valid backup to a new file even when the original is missing");
    auto recovered = Store::open(recoveredPath, error);
    if (recovered) {
        History history(*recovered);
        check(!backup::isBackup(*recovered) && resolves(*recovered) && history.undo().ok &&
                  history.redo().ok && resolves(*recovered),
              "the recovery is editable and media references still work after Undo and Redo");
    } else {
        check(false, "open the restored project for editing");
    }
    check(!backup::recover(first.path, recoveredPath).ok && fs::is_regular_file(first.path) &&
              !backup::recover(unmarked, fixture.target("recovered", "Ordinary.adi")).ok,
          "recovery never overwrites an existing file or accepts an unmarked file as a backup");

    auto replacement = Store::create(fixture.source, error);
    check(replacement && makeTimedBackup(*replacement, stamp + 10).expired.empty(),
          "a new project with the old filename preserves the previous project's backups");

    if (!rotated.expired.empty()) {
        { std::ofstream changed(first.path, std::ios::app); changed << "later file contents"; }
        check(!rotated.expired.front().leaseForTrash(),
              "an expired candidate edited after enumeration cannot be sent to trash");
    }
}

// A clock set back (a dual-boot PC whose systems disagree about the hardware clock, a manual
// correction) makes the next backup carry the earliest stored time. The newest backup must not be
// the one offered to the Recycle Bin: the oldest of the others goes instead.
void backupsAfterTheClockGoesBack() {
    Fixture fixture;
    auto& store = *fixture.store;
    constexpr std::int64_t stamp = 1795737600000000;
    constexpr std::int64_t hour = 3'600'000'000;
    bool nothingRotated = true;
    for (std::int64_t number = 1; number <= 10; ++number)
        nothingRotated = makeTimedBackup(store, stamp + number * hour).expired.empty() && nothingRotated;
    check(nothingRotated, "clock set back: ten backups are kept without rotating one");
    const auto behind = makeTimedBackup(store, stamp - hour);
    const auto offers = [](const backup::Result& result, const fs::path& path) {
        return std::ranges::any_of(result.expired, [&](const ProjectBackup& item) { return item.path == path; });
    };
    check(!offers(behind, behind.path) && fs::is_regular_file(behind.path),
          "clock set back: the backup just written is not offered to the Recycle Bin");
    check(behind.expired.size() == 1 && behind.expired.front().createdUtc == stamp + hour,
          "clock set back: the oldest of the other backups is offered instead");
    // The window's path for a synced project writes through Store::writeProjectBackup and then asks
    // for the expired ones with the path it wrote.
    const auto behindAgain = stamp - 2 * hour;
    fs::path writtenPath;
    const auto synced = Store::writeProjectBackup(fixture.source, behindAgain, {}, &writtenPath);
    const auto expired = backup::expiredBackups(fixture.source, writtenPath);
    check(synced.ok && fs::is_regular_file(writtenPath) && expired.size() == 2 &&
              std::ranges::none_of(expired, [&](const ProjectBackup& item) { return item.path == writtenPath; }),
          "clock set back: the newly published file is kept on the synced-project path too");
}

void rotationProtectsOnlyThePublishedBackup() {
    Fixture fixture;
    auto& store = *fixture.store;
    constexpr std::int64_t stamp = 1795737600000000;
    const auto oldest = makeTimedBackup(store, stamp);
    for (std::int64_t offset = 1; offset <= 9; ++offset)
        (void)makeTimedBackup(store, stamp + offset);

    const auto repeated = makeTimedBackup(store, stamp);
    check(repeated.path != oldest.path && fs::is_regular_file(repeated.path) && fs::is_regular_file(oldest.path) &&
              repeated.expired.size() == 1 && repeated.expired.front().path == oldest.path,
          "F3: a new backup protects only its own file when an older backup has the same UTC stamp");

    // The synced writer can reuse the lowest filename ordinal after an earlier backup is removed.
    // Even then the other backup at this timestamp is eligible, and the new file is not.
    fs::remove(oldest.path);
    fs::path writtenPath;
    const auto synced = Store::writeProjectBackup(fixture.source, stamp, {}, &writtenPath);
    const auto expired = backup::expiredBackups(fixture.source, writtenPath);
    check(synced.ok && fs::is_regular_file(writtenPath) && fs::equivalent(writtenPath, oldest.path) &&
              expired.size() == 1 && expired.front().path == repeated.path,
          "F3: synced rotation protects only the newly published path at the repeated timestamp");
}

void rotationFollowsProjectEditsAcrossClockChanges() {
    Fixture fixture;
    auto& store = *fixture.store;
    constexpr std::int64_t stamp = 1795737600000000;
    constexpr std::int64_t hour = 3'600'000'000;
    const auto edit = [&](const std::string& name) {
        OpRequest rename;
        rename.opType = "project.setName";
        rename.payload = {{"name", name}};
        if (!OpJournal(store).commit(rename).ok) throw std::runtime_error("edit the project: " + name);
    };
    std::vector<fs::path> futureBackups;
    for (std::int64_t number = 1; number <= 10; ++number) {
        edit("Before the clock change " + std::to_string(number));
        futureBackups.push_back(makeTimedBackup(store, stamp + number * hour).path);
    }

    edit("First edit with the clock behind");
    const auto firstBehind = makeTimedBackup(store, stamp);
    check(firstBehind.expired.size() == 1 && firstBehind.expired.front().path == futureBackups[0],
          "3c: the first write with the clock behind keeps the new edit");
    fs::remove(futureBackups[0]);

    // Give this newer edit the old backup spelling and metadata, without an edit-count stamp.
    {
        SQLite::Database legacy(media::pathUtf8(firstBehind.path), SQLite::OPEN_READWRITE);
        legacy.exec("UPDATE adi_meta SET key='backup_source' WHERE key='backup_origin';"
                    "UPDATE adi_meta SET key='backup_utc' WHERE key='backup_created_utc';"
                    "DELETE FROM adi_meta WHERE key='backup_edit_count';");
    }
    const auto legacyPath = firstBehind.path.parent_path() / "Source [2026-11-27 000000.000000Z].adi";
    fs::rename(firstBehind.path, legacyPath);
    const auto listed = Store::projectBackups(fixture.source, true);
    check(std::ranges::any_of(listed, [&](const ProjectBackup& item) {
              return item.path == legacyPath && item.createdUtc == stamp;
          }), "3c: the earlier backup name and UTC stamp remain readable");

    edit("Second edit with the clock behind");
    fs::path syncedPath;
    const auto synced = Store::writeProjectBackup(fixture.source, stamp - hour, {}, &syncedPath);
    const auto syncedExpired = backup::expiredBackups(fixture.source, syncedPath);
    check(synced.ok && syncedExpired.size() == 1 && syncedExpired.front().path == futureBackups[1],
          "3c: a synced backup still behind the clock keeps the previous edit in a legacy backup");
    fs::remove(futureBackups[1]);

    edit("Third edit with the clock behind");
    const auto thirdBehind = makeTimedBackup(store, stamp - 2 * hour);
    check(thirdBehind.expired.size() == 1 && thirdBehind.expired.front().path == futureBackups[2],
          "3c: repeated backed-clock writes keep both earlier edits and retire a less edited copy");
    const auto ordered = Store::projectBackups(fixture.source, true);
    check(ordered.size() > 2 && ordered[0].path == thirdBehind.path && ordered[1].createdUtc == stamp - hour &&
              ordered[2].path == legacyPath,
          "3c: the backup list follows edit count ahead of clock time, including legacy copies");
    fs::remove(futureBackups[2]);

    History history(store);
    const auto beforeUndo = history.head();
    check(history.undo().ok && history.head() != beforeUndo, "3c: Undo moves the active head back");
    const auto undone = makeTimedBackup(store, stamp - 3 * hour / 2);
    const auto afterUndo = Store::projectBackups(fixture.source, true);
    check(afterUndo.size() > 1 && afterUndo[0].path == undone.path && afterUndo[1].path == thirdBehind.path &&
              undone.expired.size() == 1 && undone.expired.front().path == futureBackups[3],
          "3c: Undo keeps the edit rank, with UTC breaking the tie between the two copies");
    fs::remove(futureBackups[3]);

    const auto preCompactionCount = OpJournal(store).count();
    UndoRetentionPolicy retained;
    retained.maxTransactions = 2;
    check(history.setUndoRetentionPolicy(retained).ok && OpJournal(store).count() < preCompactionCount,
          "3c: compact the history to fewer journal rows");
    edit("Edit after compacting the journal");
    const auto compacted = makeTimedBackup(store, stamp - 3 * hour);
    const auto afterCompaction = Store::projectBackups(fixture.source, true);
    check(afterCompaction.size() > 1 && afterCompaction[0].path == compacted.path &&
              afterCompaction[1].path == undone.path && compacted.expired.size() == 1 &&
              compacted.expired.front().path == futureBackups[4],
          "3c: edits after history compaction outrank older copies with more retained rows");
}

// ADR-0271 ("to check in the code first"): a timed backup of an open project must be a true copy. A plain
// copy of the open file misses what is still in the write-ahead file. Each backup is taken while edits are
// being written, restored, and checked: SQLite's integrity check, ADI's own check with every audio file
// hashed, and a state the project really had (its name and its count of journal entries agree).
void backupWhileEditsAreWritten() {
    using namespace std::chrono_literals;
    Fixture fixture;
    auto& store = *fixture.store;
    // About 400 pages, so a copy takes several of SQLite's backup steps (128 pages each) and edits can
    // land between them. Well under the 1000 pages after which SQLite folds the write-ahead file.
    store.db().exec("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<300) "
                    "INSERT INTO session_state(key,value) SELECT 'test.ballast.'||i,hex(randomblob(1024)) FROM n");
    std::map<std::string, int> journalAt;
    const auto edit = [&](const std::string& name) {
        OpRequest rename;
        rename.opType = "project.setName";
        rename.payload = {{"name", name}};
        if (!OpJournal(store).commit(rename).ok) throw std::runtime_error("edit the project: " + name);
        journalAt[name] = store.db().execAndGet("SELECT count(*) FROM ops").getInt();
    };
    edit("Before the backup");

    // The premise: the edit is still only in the write-ahead file, so a plain copy of the file misses it.
    {
        const auto plain = fixture.target("plain-copy", "Plain.adi");
        std::ifstream in(fixture.source, std::ios::binary);
        std::ofstream(plain, std::ios::binary) << in.rdbuf();
        // Even the fixture's project row, or its tables, may still be in the write-ahead file only: no row
        // or no project table is a miss too. Any other SQLite failure is a real one.
        bool missed = false;
        try {
            SQLite::Database copy(media::pathUtf8(plain), SQLite::OPEN_READWRITE);
            SQLite::Statement name(copy, "SELECT name FROM project");
            missed = !name.executeStep() || name.getColumn(0).getString() != "Before the backup";
        } catch (const SQLite::Exception& error) {
            missed = error.getErrorCode() == SQLITE_ERROR &&
                     std::string_view(error.what()).find("no such table: project") != std::string_view::npos;
        }
        check(missed, "backup while editing: a plain copy of the open project's file misses the newest edit");
    }

    const auto restoredState = [&](const fs::path& backupFile, const char* what) -> std::string {
        fs::path restored;
        const auto result = Store::restoreProjectBackup(fixture.source, backupFile, restored);
        StoreError error{};
        auto project = result.ok ? Store::open(restored, error, true) : nullptr;
        if (!project) {
            std::printf("restore (%s): %s\n", what, result.error.c_str());
            return {};
        }
        const auto integrity = project->db().execAndGet("PRAGMA integrity_check").getString();
        const auto report = checkProject(*project, true);
        const auto name = project->db().execAndGet("SELECT name FROM project").getString();
        const auto journal = project->db().execAndGet("SELECT count(*) FROM ops").getInt();
        const auto known = journalAt.find(name);
        const bool consistent = known != journalAt.end() && known->second == journal;
        if (integrity != "ok" || !report.clean() || !resolves(*project) || !consistent) {
            std::printf("restore (%s): integrity %s, check %s, name '%s', %d journal entries\n", what,
                        integrity.c_str(), report.clean() ? "clean" : report.findings.front().detail.c_str(),
                        name.c_str(), journal);
            return {};
        }
        return name;
    };

    // The local path: backup::prepare pins a snapshot on the owner, the worker copies it with SQLite's
    // backup interface while the owner goes on writing edits.
    constexpr std::int64_t stamp = 1795737600000000;
    backup::Job job;
    const auto prepared = backup::prepare(store, stamp, job);
    check(prepared.ok, "backup while editing: prepare the timed backup");
    if (!prepared.ok) return;
    for (int number = 1; number <= 3; ++number) edit("After the pin " + std::to_string(number));
    auto writing = std::async(std::launch::async, [&job] { return backup::write(job); });
    for (int number = 1; number <= 200 && writing.wait_for(0ms) != std::future_status::ready; ++number)
        edit("While copying " + std::to_string(number));
    const auto written = writing.get();
    check(written.file.ok, "backup while editing: the timed backup is written while edits are committed");
    if (!written.file.ok) {
        std::printf("backup: %s\n", written.file.error.c_str());
        return;
    }
    check(restoredState(written.path, "local") == "Before the backup",
          "backup while editing: the restored backup is whole, reaches its audio and holds exactly the pinned state");

    // The synced-project path (Store::writeProjectBackup): no pinned snapshot, SQLite's backup restarts
    // when the project is written between its steps. Edits are spaced as a person's are, then stop.
    auto syncedWriting = std::async(std::launch::async, [&fixture] {
        return Store::writeProjectBackup(fixture.source, stamp + 1);
    });
    for (int number = 1; number <= 20 && syncedWriting.wait_for(2ms) != std::future_status::ready; ++number)
        edit("While the synced copy runs " + std::to_string(number));
    const auto synced = syncedWriting.get();
    check(synced.ok, "backup while editing: the synced-project backup is written while edits are committed");
    if (!synced.ok) {
        std::printf("synced backup: %s\n", synced.error.c_str());
        return;
    }
    const auto listed = Store::projectBackups(fixture.source);
    const auto found = std::ranges::find_if(listed, [&](const ProjectBackup& item) { return item.createdUtc == stamp + 1; });
    check(found != listed.end() && !restoredState(found->path, "synced").empty(),
          "backup while editing: the restored synced-project backup is whole and a state the project had");
}

// A project recovered from a backup is checked as the backup was before it takes its name: SQLite's full
// integrity check, and every audio file the backup reaches reached from the recovered project's folder,
// also when it is recovered into another Projects folder and every path is rebased. A file the backup
// itself has lost does not stop the recovery: the song comes back as it was kept.
void recoveriesAreChecked() {
    Fixture fixture;
    const auto written = Store::writeProjectBackup(fixture.source, 1'800'000'000'000'000);
    const auto backups = Store::projectBackups(fixture.source);
    check(written.ok && backups.size() == 1, "recovery check: a backup to recover from");
    if (!written.ok || backups.size() != 1) return;
    fixture.store.reset();
    StoreError error{};
    const auto elsewhere = fixture.temp.path() / "other-projects";
    fs::create_directory(elsewhere);
    fs::path moved;
    const auto into = Store::restoreProjectBackup(fixture.source, backups.front().path, moved, {}, elsewhere);
    {
        auto recovered = into.ok ? Store::open(moved, error, true) : nullptr;
        check(recovered && !backup::isBackup(*recovered) && resolves(*recovered) &&
                  recovered->db().execAndGet("PRAGMA integrity_check").getString() == "ok" &&
                  checkProject(*recovered, true).clean(),
              "recovery check: a recovery into another Projects folder passes its check and reaches its audio");
        if (!into.ok) std::printf("recovery: %s\n", into.error.c_str());
    }
    fs::remove(fixture.folder / "audio" / "tone.wav");
    fs::path kept;
    const auto lost = Store::restoreProjectBackup(fixture.source, backups.front().path, kept);
    auto recovered = lost.ok ? Store::open(kept, error, true) : nullptr;
    check(recovered && !resolves(*recovered) && kept != moved,
          "recovery check: an audio file the backup itself has lost does not stop the recovery");
    if (!lost.ok) std::printf("recovery without its audio: %s\n", lost.error.c_str());
    const auto recoveredPath = fixture.target("recovered", "Recovered.adi");
    check(backup::recover(backups.front().path, recoveredPath).ok,
          "recovery check: backup::recover also recovers a backup whose audio file is lost");
}

// The review's suspected item: a song kept in a folder named "Backup" (an external drive's, say) gets its
// timed backups. The window asks backup::isBackup, which reads the stamp, not the folder's name.
void songInAFolderNamedBackup() {
    test::TempDirectory temp("project_files", "backup_named");
    const auto folder = temp.path() / "Backup";
    fs::create_directories(folder);
    StoreError error{};
    auto song = Store::create(folder / "Backup.adi", error);
    check(song != nullptr, "a song in a folder named Backup: create it");
    if (!song) return;
    check(!backup::isBackup(*song), "a song in a folder named Backup is not taken for a backup");
    backup::Job job;
    const auto prepared = backup::prepare(*song, 1795737600000000, job);
    const auto written = prepared.ok ? backup::write(job) : backup::Result{};
    check(prepared.ok && written.file.ok && written.path.parent_path() == backup::directoryFor(folder / "Backup.adi"),
          "a song in a folder named Backup gets its timed backup in its own Backup folder");
    auto saved = written.file.ok ? Store::open(written.path, error, true) : nullptr;
    check(saved && backup::isBackup(*saved), "and that backup is known by its stamp");
}

void backupIndexIntegrity() {
    constexpr std::int64_t stamp = 1'800'000'000'000'000;
    const auto corruptIndex = [](const fs::path& file) {
        SQLite::Database db(media::pathUtf8(file), SQLite::OPEN_READWRITE);
        // Leave the index B-tree and its records intact, with values from
        // tracks.name where the indexed keys should come from tracks.kind.
        db.exec("CREATE INDEX backup_test_index ON tracks(name);"
                "PRAGMA writable_schema=ON;"
                "UPDATE sqlite_schema SET sql='CREATE INDEX backup_test_index ON tracks(kind)' "
                "WHERE type='index' AND name='backup_test_index';"
                "PRAGMA writable_schema=OFF");
    };
    const auto indexMismatch = [](const fs::path& file) {
        SQLite::Database db(media::pathUtf8(file), SQLite::OPEN_READONLY);
        return db.execAndGet("PRAGMA quick_check(1)").getString() == "ok" &&
            db.execAndGet("PRAGMA integrity_check(1)").getString().find("backup_test_index") != std::string::npos;
    };
    const auto refused = [](const StoreFileResult& result) {
        return !result.ok && result.error.find("SQLite integrity check") != std::string::npos;
    };

    Fixture broken;
    broken.store.reset();
    corruptIndex(broken.source);
    check(indexMismatch(broken.source), "fixture has a secondary index mismatch detected only by the full check");
    StoreError error{};
    broken.store = Store::open(broken.source, error);
    check(broken.store != nullptr, "a structurally intact source can still open for automatic backup");
    if (!broken.store) return;
    backup::Job job;
    const auto prepared = backup::prepare(*broken.store, stamp, job);
    check(prepared.ok, "pin the source before the copy's independent integrity check");
    if (prepared.ok) {
        const auto result = std::async(std::launch::async, [&] { return backup::write(job); }).get();
        check(refused(result.file) && !fs::exists(job.path) && result.expired.empty(),
              "the pinned backup rejects an index mismatch without publishing or rotating backups");
    }
    const auto direct = Store::writeProjectBackup(broken.source, stamp + 1);
    const auto directory = backup::directoryFor(broken.source);
    check(refused(direct) && fs::is_empty(directory),
          "incremental backup also rejects an index mismatch without leaving a stage or backup");

    // Add enough non-indexed data to exceed the small-project full-check
    // budget. Only the cost-based check choice should change.
    broken.store->db().exec("CREATE TABLE backup_test_padding(data BLOB);"
                            "INSERT INTO backup_test_padding VALUES(zeroblob(5242880))");
    const auto larger = Store::writeProjectBackup(broken.source, stamp + 2);
    const auto largerBackups = Store::projectBackups(broken.source);
    check(larger.ok && largerBackups.size() == 1 && indexMismatch(largerBackups.front().path),
          "an image above the full-check budget still uses the existing structural check");

    Fixture healthy;
    const auto saved = Store::writeProjectBackup(healthy.source, stamp);
    const auto images = Store::projectBackups(healthy.source);
    check(saved.ok && images.size() == 1, "publish a healthy small backup before testing recovery verification");
    if (images.size() != 1) return;
    const auto& image = images.front().path;
    corruptIndex(image);
    check(indexMismatch(image), "corrupt only the secondary index of the already published backup");
    const auto destination = healthy.target("recovered", "Recovered.adi");
    auto legacyDestination = destination;
    check(refused(backup::recover(image, destination)) && !fs::exists(destination) &&
          refused(Store::restoreProjectBackup(healthy.source, image, legacyDestination)) && legacyDestination.empty() &&
          fs::is_regular_file(healthy.source) && fs::is_regular_file(image),
          "both recovery paths refuse the mismatched backup and preserve the source and backup files");
}

void copiesAndSwitches() {
    Fixture f;const auto before=digestProject(*f.store).text,history=historyBytes(*f.store);
    const auto projectUuid = f.store->projectUuid();
    const auto target=f.target("elsewhere");
    check(fs::exists(media::pathFromUtf8(media::pathUtf8(f.source)+"-wal")),"the source has committed WAL data");
    const auto copied=f.store->saveCopy(target, StoreFileCollision::Fail, StoreCopyPolicy::shareWithUndo);
    check(copied.ok,"Save a Copy with Undo succeeds from a live source");
    if(!copied.ok){std::printf("%s\n",copied.error.c_str());return;}
    check(f.store->path()==f.source && digestProject(*f.store).text==before && historyBytes(*f.store)==history,
          "Copy preserves the active source, rows and recorded history bytes");
    check(!fs::exists(media::pathFromUtf8(media::pathUtf8(target)+"-wal")),"the published copy is a single file before opening");
    StoreError error{};auto copy=Store::open(target,error);
    check(copy && copy->db().execAndGet("SELECT count(*) FROM audio_clips").getInt()==1 && resolves(*copy),
          "the copy includes committed WAL rows and resolves media from its new folder");
    if(!copy)return;
    check(!projectUuid.empty() && !copy->projectUuid().empty() && copy->projectUuid() != projectUuid,
          "Save a Copy with Undo has a fresh project id");
    check(copy->db().execAndGet("SELECT count(*) FROM ops").getInt()==3,"copy retains the undo transaction without a save op");
    History copiedHistory(*copy);
    check(copiedHistory.undo().ok && copy->db().execAndGet("SELECT count(*) FROM media_files").getInt()==0,
          "copy can undo the imported clip as one step");
    check(copiedHistory.redo().ok && resolves(*copy),"Redo's captured import paths are relocated too");
    {
        engine::Session session;engine::SessionSpec spec;spec.sampleRate=48000;spec.maxFrames=64;
        check(session.load(*copy,{},spec),"relocated copy loads for playback");
        session.transport().play();check(session.clips()->prime(),"relocated media primes");
        std::array<float,64> l{},r{};float* out[]{l.data(),r.data()};engine::AudioIo io;io.out=out;io.numOut=2;io.frames=64;
        session.process(io);
        check(std::all_of(l.begin(),l.end(),[](float v){return v==0.25f;}) && l==r,"relocated audio actually plays");
    }
    check(!f.store->saveCopy(target).ok && copy->db().execAndGet("SELECT name FROM project").getString()=="Original",
          "Copy refuses an existing destination");
    check(!f.store->saveCopy(f.source).ok,"Copy never overwrites its own source");
    copy.reset();
    OpJournal journal(*f.store);History activeHistory(*f.store);
    const auto client=f.store->clientId();
    const auto newPath=f.target("unicode",fs::path(u8"פרויקט.adi"));
    const auto saved=f.store->saveAs(newPath);check(saved.ok,"Save As switches to a Unicode filename");
    if(!saved.ok){std::printf("%s\n",saved.error.c_str());return;}
    check(f.store->path()==newPath && f.store->clientId()==client && !f.store->readOnly(),"Save As retains the same writer identity in the new file");
    OpRequest rename;rename.opType="project.setName";rename.payload={{"name","After Save As"}};
    check(journal.commit(rename).ok && activeHistory.canUndo(),"pre-existing journal/history objects continue editing the new file");
    auto original=Store::open(f.source,error,true);
    check(original && original->db().execAndGet("SELECT name FROM project").getString()=="Original",
          "continuing edits do not touch the original project");
    check(original && original->projectUuid() == projectUuid && f.store->projectUuid() == projectUuid,
          "Save As retains the same project id in both files");
    check(activeHistory.undo().ok && resolves(*f.store),"Undo continues in the new project with working media references");
    original.reset();f.store.reset();
    auto reopened=Store::open(newPath,error);
    check(reopened && resolves(*reopened) && History(*reopened).canUndo(),"Save As and its history survive reopen");
    check(reopened && reopened->projectUuid() == projectUuid, "reopening Save As keeps its project id");
}

void sessionCopies() {
    Fixture fixture;
    auto& store = *fixture.store;
    const auto original = store.projectUuid();
    const auto head = OpJournal(store).headSeq();
    StoreError error{};

    const auto preservedPath = fixture.target("preserve-copy");
    check(store.saveCopy(preservedPath, StoreFileCollision::Fail, StoreCopyPolicy::preserve).ok,
          "the internal preserve copy can be saved from the live project");
    auto preserved = Store::open(preservedPath, error, true);
    check(preserved && !original.empty() && preserved->projectUuid() == original,
          "the internal preserve copy retains its source project id");

    const auto copyPath = fixture.target("session-copy");
    const auto copied = store.saveSessionCopy(copyPath);
    check(copied.ok, "a session copy can be saved from the live project");
    if (!copied.ok) return;
    auto copy = Store::open(copyPath, error, true);
    check(copy && !copy->projectUuid().empty() && copy->projectUuid() != original &&
              OpJournal(*copy).headSeq() == head && resolves(*copy),
          "a session copy has its own project id and the original's history and media");

    const auto stagedPath = fixture.target("staged-session-copy");
    StoreFileSave task;
    const auto prepared = store.prepareFileSave(stagedPath, StoreSaveKind::sessionCopy, task);
    check(prepared.ok, "the owner can pin a session copy for the file worker");
    if (!prepared.ok) return;
    const auto staged = std::async(std::launch::async, [&] { return task.write(); }).get();
    check(staged.ok, "the file worker publishes a complete session copy");
    if (!staged.ok) return;
    check(!store.adoptFileSave(task).ok, "a session copy cannot replace the active project");
    auto workerCopy = Store::open(stagedPath, error, true);
    check(copy && workerCopy && !workerCopy->projectUuid().empty() &&
              workerCopy->projectUuid() != original && workerCopy->projectUuid() != copy->projectUuid() &&
              OpJournal(*workerCopy).headSeq() == head && resolves(*workerCopy),
          "the staged copy has its own id and includes the pinned history and media");
    check(!original.empty() && store.projectUuid() == original && store.path() == fixture.source &&
              OpJournal(store).headSeq() == head,
          "neither session copy changes the active source's path, project id or head");
}
void sharedCopyPrivacy() {
    Fixture fixture;
    auto& source = *fixture.store;
    source.db().exec("UPDATE adi_meta SET value='source-project-identity' WHERE key='project_uuid';"
                     "INSERT INTO remote_hosts(id,host,port,enabled) VALUES(1,'example.invalid',1234,1);");
    OpRequest edit;
    edit.opType = "project.setName";
    edit.payload = {{"name", "Current music"}};
    edit.actor = Actor::Agent;
    edit.actorDetail = "TEST_AGENT_REQUEST_SOURCE";
    edit.label = edit.actorDetail;
    check(OpJournal(source).commit(edit).ok, "privacy fixture has a committed agent edit");
    source.db().exec("INSERT INTO agent_requests(txn_id,request,created_utc) "
                     "SELECT MAX(txn_id),'TEST_AGENT_REQUEST_SOURCE',0 FROM ops;"
                     "INSERT INTO history_snapshots(name,op_seq,branch_id,created_utc) "
                     "SELECT 'Milestone',head_seq,id,0 FROM op_branches WHERE is_current=1;");
    source.db().exec(R"(INSERT INTO session_state VALUES('devices.reported_latency',
        '{"version":1,"sample_rate":48000,"history_head":null,"devices":[]}');)");
    const auto defaultPath = fixture.target("share-default");
    const auto withUndoPath = fixture.target("share-with-undo");
    check(source.saveCopy(defaultPath).ok, "sharing defaults to fresh undo history");
    StoreFileSave job;
    check(source.prepareFileSave(withUndoPath, StoreSaveKind::copy, job, StoreFileCollision::Fail,
        nullptr, StoreCopyPolicy::shareWithUndo).ok && job.write().ok, "the prepared copy can keep Undo history");
    StoreError error{};
    auto plain = Store::open(defaultPath, error);
    auto withUndo = Store::open(withUndoPath, error);
    check(plain && withUndo, "both shared copies reopen");
    if (!plain || !withUndo) return;

    for (auto* share : {plain.get(), withUndo.get()}) {
        auto& db = share->db();
        check(db.execAndGet("SELECT name FROM project").getString() == "Current music",
              "the current musical change survives each history policy");
        check(db.execAndGet("SELECT COUNT(*) FROM agent_requests").getInt() == 0 &&
              db.execAndGet("SELECT enabled FROM remote_hosts").getInt() == 0 &&
              db.execAndGet("SELECT value FROM adi_meta WHERE key='project_uuid'").getString() != "source-project-identity",
              "sharing removes agent requests and detaches authorization while keeping the server entry");
        std::ifstream file(share->path(), std::ios::binary);
        const std::string bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        check(bytes.find("TEST_AGENT_REQUEST_SOURCE") == std::string::npos,
              "private request text is gone from the published database bytes");
    }
    check(plain->db().execAndGet("SELECT COUNT(*) FROM session_state WHERE key='devices.reported_latency'").getInt() == 0 &&
          withUndo->db().execAndGet("SELECT COUNT(*) FROM session_state WHERE key='devices.reported_latency'").getInt() == 1,
          "fresh history omits a stale latency report and kept history retains its measured point");
    History clean(*plain);
    check(!clean.canUndo() && !clean.canRedo() &&
          plain->db().execAndGet("SELECT COUNT(*) FROM history_snapshots").getInt() == 0 &&
          plain->db().execAndGet("SELECT COUNT(*) FROM ops WHERE op_type<>'history.root'").getInt() == 0,
          "the default copy has no prior edit or saved history point");
    auto replay = Store::create(defaultPath.parent_path() / "Replay.adi", error);
    check(replay && History::restoreReplayBase(*plain, *replay).ok &&
          digestProject(*replay).text == digestProject(*plain).text,
          "fresh history can replay from the copied musical state");
    edit.actor = Actor::User;
    edit.actorDetail.clear();
    edit.label = "Rename";
    edit.payload = {{"name", "Edited copy"}};
    check(OpJournal(*plain).commit(edit).ok && clean.undo().ok && !clean.canUndo() &&
          plain->db().execAndGet("SELECT name FROM project").getString() == "Current music",
          "the first new edit undoes back to the copied song");
    History retained(*withUndo);
    const auto next = retained.nextUndo();
    check(next && next->label == "Agent edit" && next->actorDetail.empty() &&
          withUndo->db().execAndGet("SELECT COUNT(*) FROM history_snapshots").getInt() == 1 &&
          retained.undo().ok && withUndo->db().execAndGet("SELECT name FROM project").getString() == "Original",
          "keeping Undo preserves history and milestones without sensitive labels");
    check(source.db().execAndGet("SELECT request FROM agent_requests").getString() == "TEST_AGENT_REQUEST_SOURCE" &&
          source.db().execAndGet("SELECT enabled FROM remote_hosts").getInt() == 1 &&
          source.db().execAndGet("SELECT value FROM adi_meta WHERE key='project_uuid'").getString() ==
              "source-project-identity" && History(source).canUndo(),
          "sharing leaves the source request, authorization, and undo history intact");
}

void writesAfterFolderReplacement() {
#if !defined(_WIN32)
    Fixture f;
    const auto path = f.target("Open");
    if (!f.store->saveAs(path).ok) throw std::runtime_error("save moved project fixture");
    fs::rename(path.parent_path(), f.temp.path() / "Moved");
    fs::create_directory(path.parent_path());
    StoreError error{};
    auto replacement = Store::createNewProject(path, error);
    if (!replacement || !replacement->close()) throw std::runtime_error("replacement project fixture");
    const auto item = library::capture(*f.store, 1, std::nullopt);
    const auto target = path.parent_path() / "Track.adi";
    const auto saved = library::save(item, target);
    check(!saved.ok && saved.error == kProjectMoved && !fs::exists(target),
          "saving a track into Current Project must not write into a replacement folder");
    // The chosen destination can name the song's folder through a link, as
    // /var does for /private/var on a Mac.
    const auto alias = f.temp.path() / "Link";
    fs::create_directory_symlink(f.temp.path(), alias);
    const auto linked = alias / "Open" / "Linked track.adi";
    const auto throughLink = library::save(item, linked);
    check(!throughLink.ok && throughLink.error == kProjectMoved && !fs::exists(linked),
          "a replacement folder named through a link is refused too");
    const auto elsewhere = alias / "Moved" / "Kept track.adi";
    check(library::save(item, elsewhere).ok && fs::exists(elsewhere),
          "a folder outside the open song still takes the track");
    bool refused = false;
    try {
        (void)render::PinnedProject::capture(*f.store);
    } catch (const std::exception &e) {
        refused = std::string(e.what()) == kProjectMoved;
    }
    check(refused, "a render cannot create a pinned copy in a replacement project folder");
    backup::Job job;
    const auto prepared = backup::prepare(*f.store, 1700000000000000LL, job);
    check(!prepared.ok && prepared.error == kProjectMoved && !fs::exists(path.parent_path() / "Backup"),
          "backup preparation refuses the replaced project before creating a backup directory");
#endif
}
void collectAfterFolderMove() {
#if !defined(_WIN32)
    Fixture f;
    const auto path = f.target("Copy");
    if (!f.store->saveAs(path).ok) throw std::runtime_error("save collection fixture");
    const auto moved = f.temp.path() / "Moved";
    fs::rename(path.parent_path(), moved);
    const auto collected = f.store->collectAllAndSave();
    check(!collected.ok, "Collect cannot commit a link into the old folder after a move");
    check(!fs::exists(path.parent_path()),
          "Collect refuses a moved project without recreating its old folder");
    if (!fs::exists(path.parent_path())) fs::rename(moved, path.parent_path());
#endif
}
void namedSaveAsKeepsMediaReferences() {
    const fs::path recording = "Samples/Recorded/Audio.wav";
    Fixture f(recording);
    const auto target = f.target("new-project", "Variation.adi");
    const auto originalTake = f.folder / recording;
    const auto saved = f.store->saveAs(target);
    check(saved.ok, "Save As switches an already named song to a new project folder");
    check(saved.warning.find("Audio.wav") != std::string::npos,
          "PD-17: Save As names a sample that still depends on the original project");
    if (!saved.ok) return;

    const auto resolvedTake = [&] {
        std::string error;
        return media::resolveMedia(media::projectFolder(*f.store), media::mediaRow(f.store->db(), 10), error);
    };
    const auto linked = resolvedTake();
    check(fs::exists(f.source) && !linked.empty() && fs::equivalent(linked, originalTake),
          "named Save As preserves the original project and keeps referencing its audio");

    const auto hidden = f.temp.path() / "renamed-original";
    fs::rename(f.folder, hidden);
    check(resolvedTake().empty(), "named Save As depends on the original media until it is collected");
    fs::rename(hidden, f.folder);

    const auto collected = f.store->collectAllAndSave();
    check(collected.ok, "Collect All and Save copies the media into the new project");
    if (!collected.ok) return;
    fs::rename(f.folder, hidden);
    const auto local = resolvedTake();
    const auto relative = local.lexically_normal().lexically_relative(media::projectFolder(*f.store));
    check(!local.empty() && !relative.empty() && *relative.begin() != "..",
          "the collected variation still resolves its own copy after the original project moves");
}
void refusalsAndMissingMedia() {
    Fixture f;const auto target=f.target("pending");
    {
        SQLite::Transaction transaction(f.store->db());
        check(!f.store->saveCopy(target).ok && !fs::exists(target),"Copy refuses an uncommitted transaction without a file");
    }
    {
        SQLite::Statement statement(f.store->db(),"SELECT name FROM project");
        check(!f.store->saveAs(target).ok && !fs::exists(target),"Save As refuses live SQL statements before creating a file");
    }
    check(!f.store->saveCopy(f.temp.path()/"absent/Copy.adi").ok,"Copy reports a missing destination directory");
    fs::remove(f.folder/"audio/tone.wav");
    check(f.store->saveCopy(target).ok,"a project with missing media can still be saved");
    {audio::WavWriter wave(f.folder/"audio/tone.wav",48000,1,audio::WavFormat::Float32);
        std::array<float,512> samples{};samples.fill(0.25f);wave.write(samples.data(),512);}
    StoreError error{};auto copy=Store::open(target,error);
    check(copy && resolves(*copy),"the missing file's original location is retained for later recovery");
    const auto bad=f.target("invalid");
    f.store->db().exec("UPDATE ops SET payload=X'FF' WHERE op_type='media.import'");
    check(!f.store->saveCopy(bad, StoreFileCollision::Fail, StoreCopyPolicy::shareWithUndo).ok && !fs::exists(bad),"unreadable captured media history fails without publishing a broken copy");
    check(fs::is_empty(bad.parent_path()),"failed saves remove their private staging directory");
}
void readOnlySource() {
    Fixture f;StoreError error{};auto source=Store::open(f.source,error,true);
    check(source && source->saveCopy(f.target("readonly-copy")).ok,"read-only projects can be copied");
    check(source && source->saveAs(f.target("readonly-save-as")).ok && !source->readOnly(),
          "Save As makes an editable project from a supported read-only source");
}
void writeProtectedSource() {
    // A project file the system protects from writing (a read-only attribute, a locked template, a
    // read-only medium) opens read-only, as an unsupported major does, and Save As makes it editable.
    Fixture f;
    f.store.reset();
    const auto writeBits = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
    struct Unprotect {
        fs::path path;
        ~Unprotect() { std::error_code ignored; fs::permissions(path, fs::perms::owner_write, fs::perm_options::add, ignored); }
    } unprotect{f.source};
    fs::permissions(f.source, writeBits, fs::perm_options::remove);
    if (std::ofstream(f.source, std::ios::binary | std::ios::app).is_open()) {
        // An administrator writes to a protected file; the system refuses nothing to test.
        std::printf("SKIP write-protected project checks: this user may write a protected file\n");
        return;
    }
    const auto before = fs::file_size(f.source);
    StoreError error{};
    auto opened = Store::open(f.source, error);
    check(opened && error == StoreError::Ok && opened->readOnly(),
          "a write-protected project opens read-only instead of failing");
    if (!opened) {
        std::printf("write-protected open: %s\n", toString(error));
        return;
    }
    check(opened->db().execAndGet("SELECT name FROM project").getString() == "Original" && resolves(*opened),
          "the write-protected project's content and media are readable");
    OpRequest rename;
    rename.opType = "project.setName";
    rename.payload = {{"name", "Edited after Save As"}};
    check(!OpJournal(*opened).commit(rename).ok, "an edit is refused while the file is write-protected");
    const auto target = f.target("write-protected-save-as");
    const auto saved = opened->saveAs(target);
    check(saved.ok && !opened->readOnly() && opened->path() == target && OpJournal(*opened).commit(rename).ok &&
              resolves(*opened),
          "Save As makes an editable project from a write-protected one");
    if (!saved.ok) std::printf("write-protected Save As: %s\n", saved.error.c_str());
    opened.reset();
    auto original = Store::open(f.source, error, true);
    check(original && original->db().execAndGet("SELECT name FROM project").getString() == "Original" &&
              fs::file_size(f.source) == before,
          "the write-protected file itself is left as it was");
    StoreError exclusiveError{};
    check(!Store::openForHeadlessApply(f.source, exclusiveError) && exclusiveError != StoreError::Ok,
          "an exclusive open for writing still refuses a write-protected file");
}
void historyBranches() {
    Fixture f;auto& s=*f.store;
    fs::copy_file(f.folder/"audio/tone.wav",f.folder/"moved.wav");
    check(media::relinkMedia(s,10,"moved.wav").ok,"history relink fixture");
    History history(s);
    check(history.undo().ok,"relink can be undone before forking");
    OpRequest rename;rename.opType="project.setName";rename.payload={{"name","Fork"}};
    check(OpJournal(s).commit(rename).ok,"fork from the imported project");
    std::int64_t firstBranch=0;for(const auto& branch:history.branches())if(!branch.isCurrent)firstBranch=branch.id;
    const auto target=f.target("branched");check(s.saveCopy(target, StoreFileCollision::Fail, StoreCopyPolicy::shareWithUndo).ok,"copy includes inactive branches");
    StoreError error{};auto copy=Store::open(target,error);if(!copy)return;
    History copied(*copy);
    check(copied.switchToBranch(firstBranch).ok && resolves(*copy) && media::mediaRow(copy->db(),10).at("rel_path").is_null() && media::mediaRow(copy->db(),10).at("abs_path_hint").get<std::string>().ends_with("moved.wav"),"switching to the old branch replays relocated relink paths");
    check(copied.undo().ok && resolves(*copy),"relink inverse paths are relocated too");
    check(copied.redo().ok,"restore relink for unlink capture");
    OpRequest detach;detach.opType="clip.detachAudio";detach.payload={{"id",5}};
    OpRequest unlink;unlink.opType="media.unlink";unlink.payload={{"id",10}};
    check(OpJournal(*copy).commit(std::vector<OpRequest>{detach,unlink}).ok,"capture an absent media row in unlink's inverse");
    const auto third=f.target("third");check(copy->saveCopy(third, StoreFileCollision::Fail, StoreCopyPolicy::shareWithUndo).ok,"a relocated copy can itself be copied");
    auto final=Store::open(third,error);
    check(final && History(*final).undo().ok && resolves(*final),"unlink's captured media row resolves after two relocations");
}
void pendingRedoCopy() {
    Fixture f;
    auto &source = *f.store;
    fs::copy_file(f.folder / "audio/tone.wav", f.folder / "pending.wav");
    check(media::relinkMedia(source, 10, "pending.wav").ok && History(source).undo().ok,
          "the recorded relink is pending while the current song still uses the old path");
    const auto target = f.target("pending-redo");
    const auto saved = source.saveCopy(target, StoreFileCollision::Fail, StoreCopyPolicy::shareWithUndo);
    check(saved.ok, "a history-preserving copy relocates and retains the pending checkpoint");
    if (!saved.ok) return;
    StoreError error{};
    auto copy = Store::open(target, error);
    if (!copy) { check(false, "the pending copy reopens"); return; }
    copy->db().exec("UPDATE project SET notes='Changed in the copied song while undone'");
    OpRequest rename;
    rename.opType = "project.setName";
    rename.payload = {{"name", "Fork"}};
    const auto forked = OpJournal(*copy).commit(rename);
    check(forked.ok && forked.keptRedoBranch, "forking the reopened copy names the pending state");
    constexpr auto prepared = History::StoredRestore::SessionReloadPrepared;
    if (forked.ok && forked.keptRedoBranch) {
        check(History(*copy).restoreKeptRedo(*forked.keptRedoBranch, prepared).ok && resolves(*copy) &&
                  media::mediaRow(copy->db(), 10).at("rel_path").is_null() &&
                  media::mediaRow(copy->db(), 10).at("abs_path_hint").get<std::string>().ends_with("pending.wav") &&
                  copy->db().execAndGet("SELECT notes FROM project WHERE id=1").getString().empty(),
              "the copied kept state restores its relocated WAV and the original project rows");
    }
}
void symlinkedDestination() {
    // SQLite resolves the symlinks in a path it opens and projectFolder() reads that
    // spelling: macOS's temporary folder /var/... opens as /private/var/... A copy
    // saved through a symlink to a folder at another depth must count its relative
    // media paths from the folder it opens in, not from the caller's spelling.
    Fixture f;const auto real=f.temp.path()/"nested/real";fs::create_directories(real);
    std::error_code linked;fs::create_directory_symlink(real,f.temp.path()/"link",linked);
    if(linked){
#if defined(_WIN32)
        // Windows grants symlinks only to elevated or Developer Mode sessions.
        std::printf("SKIP symlinked destination checks: %s\n",linked.message().c_str());
#else
        // Unix always grants one here: a refusal fails rather than drops the guard.
        check(false,"the test folder takes a directory symlink");
#endif
        return;
    }
    const auto target=f.temp.path()/"link/Copy.adi";
    check(f.store->saveCopy(target, StoreFileCollision::Fail, StoreCopyPolicy::shareWithUndo).ok,
          "Copy publishes through a symlinked destination folder");
    StoreError error{};auto copy=Store::open(target,error);
    check(copy && resolves(*copy),"a copy saved through a symlink resolves media from the folder it opens in");
    if(!copy)return;
    History history(*copy);
    check(history.undo().ok && history.redo().ok && resolves(*copy),"its captured import paths resolve there too");
}
void checkpointRelocation() {
    Fixture f;History history(*f.store);UndoRetentionPolicy policy;policy.maxTransactions=2;
    f.store->db().exec("INSERT INTO remote_hosts(id,host,port,enabled) VALUES(1,'example.invalid',1234,1)");
    check(history.setUndoRetentionPolicy(policy).ok,"checkpoint relocation policy");
    for(const char* name:{"A","B","C"}){OpRequest edit;edit.opType="project.setName";edit.payload={{"name",name}};if(!OpJournal(*f.store).commit(edit).ok)throw std::runtime_error("checkpoint edit");}
    const auto hash=f.store->db().execAndGet("SELECT state_hash FROM history_checkpoint_content WHERE id=1").getString();
    const auto copyPath=f.target("checkpoint-copy");check(f.store->saveCopy(copyPath, StoreFileCollision::Fail, StoreCopyPolicy::shareWithUndo).ok,
        "copy a compacted project with checkpoint media");
    StoreError error{};auto copy=Store::open(copyPath,error);check(copy!=nullptr,"compacted copy reopens");if(!copy)return;
    auto replay=Store::create(copyPath.parent_path()/"Replay.adi",error);
    if(!replay)throw std::runtime_error("checkpoint replay fixture (Replay.adi): "+std::string(toString(error)));
    check(History::restoreReplayBase(*copy,*replay).ok && resolves(*replay),"copied legacy checkpoint resolves media from its relocated folder");
    check(replay->db().execAndGet("SELECT enabled FROM remote_hosts").getInt() == 0 &&
          f.store->db().execAndGet("SELECT enabled FROM remote_hosts").getInt() == 1,
          "replaying kept history cannot restore the source's server enable flag");
    const auto copiedHash=copy->db().execAndGet("SELECT state_hash FROM history_checkpoint_content WHERE id=1").getString();
    check(copiedHash!=hash && f.store->db().execAndGet("SELECT state_hash FROM history_checkpoint_content WHERE id=1").getString()==hash,"copy refreshes its checkpoint content identity without changing source content");
    auto cached=Store::create(copyPath.parent_path()/"Cached.adi",error);
    if(!cached)throw std::runtime_error("cached replay fixture (Cached.adi): "+std::string(toString(error)));
    {SQLite::Transaction transaction(cached->db());history_detail::installCheckpoint(*cached,history_detail::readCheckpointContent(copy->db(),copiedHash));transaction.commit();}
    check(resolves(*cached) && digestProject(*cached).text==digestProject(*replay).text,"content-addressed checkpoint and compatibility image relocate identically");
}
void networkMediaBesideTheSong() {
    // A save into the song's own folder moves nothing, so a file named on a network drive cannot stop it.
    const std::string unc="//nas.invalid/samples/pad.wav";
    const auto savedOk=[](const StoreFileResult& result,const char* name){
        check(result.ok,name);if(!result.ok)std::printf("  %s\n",result.error.c_str());
        return result.ok;
    };
    const auto rowOnNetwork=[&](Store& s){
        SQLite::Statement row(s.db(),"UPDATE media_files SET rel_path=NULL,abs_path_hint=? WHERE id=10");
        row.bind(1,unc);row.exec();
    };
    const auto importOnNetwork=[&](Store& s){
        std::vector<std::byte> encoded;
        {
            SQLite::Statement op(s.db(),"SELECT payload FROM ops WHERE op_type='media.import'");
            if(!op.executeStep())throw std::runtime_error("network import fixture");
            const auto bytes=op.getColumn(0);std::string error;
            auto captured=decodeFromLog({static_cast<const std::byte*>(bytes.getBlob()),static_cast<std::size_t>(bytes.getBytes())},error);
            if(!captured)throw std::runtime_error(error);
            captured->at("row")["rel_path"]=nullptr;captured->at("row")["abs_path_hint"]=unc;
            encoded=encodePayload(*captured);
        }
        SQLite::Statement write(s.db(),"UPDATE ops SET payload=? WHERE op_type='media.import'");
        write.bind(1,encoded.data(),static_cast<int>(encoded.size()));write.exec();
    };
    const auto hint=[](Store& s,int id){
        return s.db().execAndGet("SELECT abs_path_hint FROM media_files WHERE id="+std::to_string(id)).getString();
    };
    StoreError error{};
    {
        Fixture f;rowOnNetwork(*f.store);
        const auto outside=f.temp.path()/"outside.wav";
        std::ofstream(outside,std::ios::binary)<<"changed by another program";
        SQLite::Statement other(f.store->db(),"INSERT INTO media_files(id,hash_blake3,orig_name,abs_path_hint) VALUES(11,?,'outside.wav',?)");
        other.bind(1,std::string(64,'0'));other.bind(2,media::pathUtf8(outside));other.exec();
        const auto shared=f.folder/"Shared.adi";
        const auto result=f.store->saveCopy(shared);
        savedOk(result,"Save a Copy beside a song whose media row names a network file");
        check(result.warning.find("outside.wav")!=std::string::npos,"the same pass still names a changed file");
        const auto kept=Store::open(shared,error,true);
        check(kept && hint(*kept,10)==unc && hint(*kept,11)==media::pathUtf8(outside),"the copy keeps both paths verbatim");
        check(!f.store->saveCopy(f.target("network-row")).ok,"a copy into another folder still refuses the network row");
#if defined(_WIN32)
        savedOk(f.store->saveCopy(f.temp.path()/"ORIGINAL"/"Spelled.adi"),"another spelling of the folder is the same folder");
#endif
        other.reset();
    }
    {
        Fixture f;rowOnNetwork(*f.store);
        savedOk(f.store->saveAs(f.folder/"Renamed.adi"),"Save As beside a song whose media row names a network file");
        check(f.store->path()==f.folder/"Renamed.adi" && hint(*f.store,10)==unc,"Save As switches and keeps the path verbatim");
    }
    {
        Fixture f;importOnNetwork(*f.store);const auto history=historyBytes(*f.store);
        const auto target=f.folder/"With Undo.adi";
        savedOk(f.store->saveCopy(target,StoreFileCollision::Fail,StoreCopyPolicy::shareWithUndo),
                "Save a Copy beside a song whose old import names a network file");
        const auto copy=Store::open(target,error,true);
        check(copy && historyBytes(*copy)==history,"the copied Undo history keeps its paths verbatim");
        check(!f.store->saveCopy(f.target("network-op"),StoreFileCollision::Fail,StoreCopyPolicy::shareWithUndo).ok,
              "a copy into another folder still refuses the network import");
        savedOk(f.store->saveAs(f.folder/"Renamed.adi"),"Save As beside a song whose old import names a network file");
        check(historyBytes(*f.store)==history,"Save As keeps the old import verbatim");
    }
    {
        Fixture f;rowOnNetwork(*f.store);importOnNetwork(*f.store);
        UndoRetentionPolicy policy;policy.maxTransactions=2;
        check(History(*f.store).setUndoRetentionPolicy(policy).ok,"network undo state policy");
        for(const char* name:{"A","B","C"}) {
            OpRequest edit;edit.opType="project.setName";edit.payload={{"name",name}};
            if(!OpJournal(*f.store).commit(edit).ok)throw std::runtime_error("network undo state edit");
        }
        const auto hash=f.store->db().execAndGet("SELECT state_hash FROM history_checkpoint_content WHERE id=1").getString();
        check(history_detail::readCheckpointContent(f.store->db(),hash).dump().find(unc)!=std::string::npos,
              "the stored undo state names the network file");
        const auto target=f.folder/"Compacted.adi";
        savedOk(f.store->saveCopy(target,StoreFileCollision::Fail,StoreCopyPolicy::shareWithUndo),
                "Save a Copy beside a song whose stored undo state names a network file");
        const auto copy=Store::open(target,error,true);
        check(copy && copy->db().execAndGet("SELECT state_hash FROM history_checkpoint_content WHERE id=1").getString()==hash,
              "the copied undo state is unchanged");
        savedOk(f.store->saveAs(f.folder/"Renamed.adi"),"Save As beside a song whose stored undo state names a network file");
    }
}
void unknownMajorAndReaders() {
    Fixture f;f.store->db().exec("PRAGMA busy_timeout=0");
    {
        SQLite::Database reader(media::pathUtf8(f.source),SQLite::OPEN_READONLY);
        reader.exec("BEGIN");(void)reader.execAndGet("SELECT count(*) FROM tracks").getInt();
        const auto result=f.store->saveAs(f.target("busy-reader"));
        check(result.ok && !result.warning.empty(),"a held reader reports old-WAL cleanup as a warning after a successful switch");
        check(reader.execAndGet("SELECT count(*) FROM clips").getInt()==1,"the held reader's original data remains intact");
        reader.exec("ROLLBACK");
    }
    const auto future=f.target("future-source");
    {
        StoreError error{};auto s=Store::create(future,error);
        // DF-E12 (c): a refused create is a failed check, not a null dereference.
        check(s!=nullptr,"the future-major fixture is created");
        if(s)s->db().exec("PRAGMA user_version=2000");
    }
    StoreError error{};auto newer=Store::open(future,error);
    check(newer && error==StoreError::SchemaTooNew && newer->readOnly(),"unknown major fixture opens read-only");
    const auto target=f.target("future-copy");
    check(!newer->saveCopy(target).ok && !fs::exists(target), "unknown format is not published as a shared copy");
    const auto copied=newer->saveCopy(target, StoreFileCollision::Fail, StoreCopyPolicy::preserve);
    check(copied.ok && !copied.warning.empty(),"internal backup can copy an unknown major verbatim");
    auto reopened=Store::open(target,error);
    check(reopened && reopened->schemaMajor()==2 && reopened->readOnly(),"the future copy keeps its version and read-only policy");
    const auto refused=f.target("future-save-as");
    check(!newer->saveAs(refused).ok && !fs::exists(refused),"Save As cannot turn an unsupported major into an editable project");
}

void failedFirstSaveRollsBackPublishedMedia() {
    Fixture fixture;
    auto& store = *fixture.store;
    const auto destination = fixture.target("failed-first-save", "Song.adi");
    const auto destinationAudio = destination.parent_path() / "audio";
    const auto ownedTake = destinationAudio / "tone.wav";
    const auto unrelated = destinationAudio / "unrelated.wav";
    fs::create_directory(destinationAudio);
    std::ofstream(unrelated, std::ios::binary) << "another take";
    const auto unrelatedHash = media::blake3File(unrelated).hex;
    const auto original = fixture.folder / "audio" / "tone.wav";
    const auto originalHash = media::blake3File(original).hex;
    const auto before = digestProject(store).text;

    StoreFileSave saveTask;
    const auto prepared = store.prepareFileSave(destination, StoreSaveKind::firstSave, saveTask);
    check(prepared.ok, "first-save rollback fixture pins the unnamed song");
    if (!prepared.ok) return;

    std::string collisionHash;
    const auto result = saveTask.write({}, [&](StoreSaveProgress progress) {
        if (progress.phase != StoreSavePhase::publishing) return;
        // The chooser's name was free at admission. This file wins the race at publication,
        // after the save has prepared its media and before it publishes the staged database.
        std::ofstream(destination, std::ios::binary) << "another writer won the destination";
        collisionHash = media::blake3File(destination).hex;
    });
    check(!collisionHash.empty() && !result.ok && result.error.find("publish project:") != std::string::npos,
          "first save fails at database publication after publishing its media");
    check(!fs::exists(ownedTake) && media::blake3File(unrelated).hex == unrelatedHash &&
          media::blake3File(destination).hex == collisionHash,
          "failed first save removes its published take and keeps the other writer's files");
    check(store.path() == fixture.source && fs::exists(fixture.source) && !originalHash.empty() &&
          media::blake3File(original).hex == originalHash && digestProject(store).text == before && resolves(store),
          "failed first save keeps the unnamed song and its original take");
}

void stagedFileSaves() {
    Fixture fixture;
    auto& store = *fixture.store;
    store.db().exec("CREATE TABLE save_pages(bytes BLOB); INSERT INTO save_pages VALUES(zeroblob(2097152));");

    const auto copyPath = fixture.target("staged-copy");
    StoreFileSave copyTask;
    const auto pinned = store.prepareFileSave(copyPath, StoreSaveKind::copy, copyTask);
    check(pinned.ok, "prepare a copy of the current WAL snapshot");
    if (!pinned.ok) return;
    store.db().exec("UPDATE project SET name='Edited after pin' WHERE id=1");
    std::vector<StoreSaveProgress> progress;
    const auto written = std::async(std::launch::async, [&] {
        return copyTask.write({}, [&](StoreSaveProgress step) { progress.push_back(step); });
    }).get();
    check(written.ok && !copyTask.cancelled(), "file worker writes the pinned project");
    if (!written.ok) return;
    const auto complete = std::find_if(progress.begin(), progress.end(), [](const auto& step) {
        return step.phase == StoreSavePhase::copying && step.pagesCopied == step.totalPages;
    });
    check(!progress.empty() && progress.front().phase == StoreSavePhase::copying &&
          progress.front().pagesCopied > 0 && progress.front().pagesCopied < progress.front().totalPages &&
          complete != progress.end() && std::distance(complete, progress.end()) == 3 &&
          std::next(complete)->phase == StoreSavePhase::relocating && progress.back().phase == StoreSavePhase::publishing &&
          progress.back().pagesCopied == complete->totalPages && progress.back().totalPages == complete->totalPages,
          "worker reports chunked page progress before relocation and publication");
    StoreError error{};
    auto copy = Store::open(copyPath, error, true);
    check(copy && copy->db().execAndGet("SELECT name FROM project").getString() == "Original" &&
          copy->db().execAndGet("SELECT count(*) FROM audio_clips").getInt() == 1 && resolves(*copy) &&
          store.db().execAndGet("SELECT name FROM project").getString() == "Edited after pin",
          "copy contains committed WAL edits at invocation and rebases media while the owner stays current");

    const auto cancelPath = fixture.target("cancelled");
    StoreFileSave cancelTask;
    check(store.prepareFileSave(cancelPath, StoreSaveKind::copy, cancelTask).ok, "pin a cancelable copy");
    std::stop_source stop;
    const auto cancelled = std::async(std::launch::async, [&] {
        return cancelTask.write(stop.get_token(), [&](StoreSaveProgress step) {
            if (step.phase == StoreSavePhase::copying) stop.request_stop();
        });
    }).get();
    check(!cancelled.ok && cancelTask.cancelled() && fs::is_empty(cancelPath.parent_path()),
          "cancelling between backup chunks discards the stage without publishing");

    const auto stalePath = fixture.target("stale-save-as");
    StoreFileSave staleTask;
    const auto source = appliedSource(store);
    check(store.prepareFileSave(stalePath, StoreSaveKind::saveAs, staleTask).ok, "pin a prospective Save As");
    const auto staleCopy = std::async(std::launch::async, [&] { return staleTask.write(); }).get();
    check(staleCopy.ok, "a worker publishes a complete prospective Save As");
    {
        SQLite::Database other(media::pathUtf8(fixture.source), SQLite::OPEN_READWRITE);
        other.exec("UPDATE project SET name='External edit' WHERE id=1");
    }
    const auto stale = store.adoptFileSave(staleTask);
    auto frozen = Store::open(stalePath, error, true);
    check(!stale.ok && stale.error.find("original project changed") != std::string::npos && source.alive() &&
          store.path() == fixture.source && store.db().execAndGet("SELECT name FROM project").getString() == "External edit" &&
          frozen && frozen->db().execAndGet("SELECT name FROM project").getString() == "Edited after pin",
          "Save As refuses to abandon a newer external commit and keeps the completed copy");

    auto readonly = Store::open(fixture.source, error, true);
    check(readonly != nullptr, "readonly source opens for asynchronous Save As");
    if (!readonly) return;
    const auto savedPath = fixture.target("readonly-staged");
    StoreFileSave saveTask;
    const auto readonlySource = appliedSource(*readonly);
    check(readonly->prepareFileSave(savedPath, StoreSaveKind::saveAs, saveTask).ok, "pin readonly Save As");
    const auto ready = std::async(std::launch::async, [&] { return saveTask.write(); }).get();
    check(ready.ok && readonly->adoptFileSave(saveTask).ok && !readonly->readOnly() && readonly->path() == savedPath &&
          appliedSource(*readonly).isReplacementOf(readonlySource) && !readonlySource.alive() && resolves(*readonly),
          "owner adopts the exact readonly snapshot as a writable successor");
    const auto folded = std::async(std::launch::async, [&] { return saveTask.closeReplacedProject(); }).get();
    check(folded.empty(), "worker closes the detached readonly source");

    const auto busyPath = fixture.target("busy-staged");
    StoreFileSave busyTask;
    check(store.prepareFileSave(busyPath, StoreSaveKind::saveAs, busyTask).ok, "pin a copy before a competing writer");
    const auto busyCopy = std::async(std::launch::async, [&] { return busyTask.write(); }).get();
    check(busyCopy.ok, "completed copy survives a competing writer at adoption");
    {
        SQLite::Database writer(media::pathUtf8(fixture.source), SQLite::OPEN_READWRITE);
        SQLite::Transaction gate(writer, SQLite::TransactionBehavior::IMMEDIATE);
        const auto start = std::chrono::steady_clock::now();
        const auto refused = store.adoptFileSave(busyTask);
        check(!refused.ok && std::chrono::steady_clock::now() - start < std::chrono::seconds(1) &&
              store.path() == fixture.source && store.db().execAndGet("PRAGMA busy_timeout").getInt() == 5000,
              "a busy external writer refuses promptly without replacing the active Store's busy timeout");
    }
    check(store.adoptFileSave(busyTask).ok && store.path() == busyPath,
          "the completed copy can be adopted once the competing writer releases without editing");
    const auto closed = std::async(std::launch::async, [&] { return busyTask.closeReplacedProject(); }).get();
    check(closed.empty(), "worker folds the old writable project after releasing the writer gate");
}

void firstSaveRetryKeepsPublishedAudio() {
    Fixture fixture;
    auto& store = *fixture.store;
    const auto destination = fixture.target("first-save-retry");
    const auto savedAudio = destination.parent_path() / "audio" / "tone.wav";
    StoreFileSave first;
    const auto prepared = store.prepareFileSave(destination, StoreSaveKind::firstSave, first);
    check(prepared.ok, "first-save retry: pin the first project image");
    if (!prepared.ok) return;
    store.db().exec("UPDATE project SET name='Edit while saving' WHERE id=1");
    const auto written = first.write();
    check(written.ok && fs::is_regular_file(savedAudio), "first-save retry: first copy publishes its audio");
    if (!written.ok) return;
    check(!store.adoptFileSave(first).ok, "first-save retry: the owner refuses the stale image");
    const auto stale = first.takeStaleCopy();
    check(stale.has_value(), "first-save retry: obtain the exact stale copy");
    if (!stale) return;
    check(fs::is_regular_file(savedAudio), "first-save retry: picking the stale copy leaves its audio in place");
    {
        SQLite::Statement activeStatement(store.db(), "SELECT name FROM project");
        StoreFileSave cannotStart;
        check(!store.prepareFileSave(destination, StoreSaveKind::firstSave, cannotStart,
                                     StoreFileCollision::ReplaceConfirmed, &*stale,
                                     StoreCopyPolicy::preserve, {}, &first).ok &&
                  fs::is_regular_file(savedAudio),
              "first-save retry: refused preflight leaves the initial copy with its audio");
    }
    StoreFileSave retry;
    const auto retryPrepared = store.prepareFileSave(destination, StoreSaveKind::firstSave, retry,
                                                      StoreFileCollision::ReplaceConfirmed, &*stale,
                                                      StoreCopyPolicy::preserve, {}, &first);
    check(retryPrepared.ok, "first-save retry: pin the current image for the same destination");
    if (!retryPrepared.ok) return;
    const auto unsupported = [](const fs::path&, const fs::path&) {
        return std::make_error_code(std::errc::operation_not_supported);
    };
    const auto retried = retry.write({}, {}, unsupported);
    check(retried.ok, "first-save retry: publish when the volume does not support replacing rename");
    StoreError error{};
    auto copy = Store::open(destination, error, true);
    check(copy && resolves(*copy), "first-save retry: the destination remains a complete playable copy");
    if (copy && retried.ok) {
        check(copy->db().execAndGet("SELECT name FROM project").getString() == "Edit while saving" &&
                  fs::is_regular_file(savedAudio) && !fs::exists(savedAudio.parent_path() / "tone (2).wav"),
              "first-save retry: the replacement contains the latest edit and reuses the unchanged audio");
    }
}

void movedSongBackupRecoveryReachesRecordedMedia() {
    Fixture fixture("Samples/Recorded/Vocal-01.wav");
    constexpr std::int64_t stamp = 1'800'000'000'000'000;
    backup::Job timedJob;
    check(backup::prepare(*fixture.store, stamp, timedJob).ok, "moved backup: prepare timed backup");
    const auto timed = backup::write(timedJob);
    check(timed.file.ok && fs::is_regular_file(timed.path), "moved backup: write timed backup");
    fs::path syncedBackup;
    const auto synced = Store::writeProjectBackup(fixture.source, stamp + 1'000'000, {}, &syncedBackup);
    check(synced.ok && fs::is_regular_file(syncedBackup), "moved backup: write synced backup");
    fixture.store.reset();

    const auto movedFolder = fixture.temp.path() / "renamed-song";
    fs::rename(fixture.folder, movedFolder);
    check(!fs::exists(fixture.folder) && fs::is_regular_file(movedFolder / "Samples/Recorded/Vocal-01.wav"),
          "moved backup: the whole song folder moved to a new path");

    const auto movedProject = movedFolder / fixture.source.filename();
    const auto movedTimed = movedFolder / "Backup" / timed.path.filename();
    const auto movedSynced = movedFolder / "Backup" / syncedBackup.filename();

    fs::path restoredSynced;
    const auto syncedResult = Store::restoreProjectBackup(movedProject, movedSynced, restoredSynced);
    check(syncedResult.ok && fs::is_regular_file(restoredSynced),
          "moved backup: restoreProjectBackup succeeds after folder move");
    StoreError error{};
    if (auto reopened = syncedResult.ok ? Store::open(restoredSynced, error, true) : nullptr) {
        const auto row = media::mediaRow(reopened->db(), 10);
        check(resolves(*reopened) && row.at("rel_path") == "Samples/Recorded/Vocal-01.wav" &&
                  row.at("abs_path_hint").is_null() &&
                  reopened->db().execAndGet("SELECT count(*) FROM adi_meta WHERE key='backup_source_folder'").getInt() == 0 &&
                  checkProject(*reopened, true).clean(),
              "moved backup: restoreProjectBackup rebinds Samples/Recorded media cleanly");
    } else {
        check(false, "moved backup: open restored synced backup");
    }

    const auto recoveredTimed = movedFolder / "Recovered Timed.adi";
    const auto timedResult = backup::recover(movedTimed, recoveredTimed);
    check(timedResult.ok && fs::is_regular_file(recoveredTimed),
          "moved backup: backup::recover succeeds after folder move");
    if (auto reopened = timedResult.ok ? Store::open(recoveredTimed, error, true) : nullptr) {
        const auto row = media::mediaRow(reopened->db(), 10);
        check(resolves(*reopened) && row.at("rel_path") == "Samples/Recorded/Vocal-01.wav" &&
                  row.at("abs_path_hint").is_null() && checkProject(*reopened, true).clean(),
              "moved backup: backup::recover rebinds Samples/Recorded media cleanly");
    } else {
        check(false, "moved backup: open recovered timed backup");
    }

    // Externally edited relocated recording surfaces SC-678 warning and drops dead old abs_path_hint.
    {
        std::ofstream editFile(movedFolder / "Samples/Recorded/Vocal-01.wav", std::ios::binary | std::ios::app);
        editFile << "LIST";
        check(editFile.good(), "moved backup: alter relocated recording");
    }
    const auto recoveredEdited = movedFolder / "Recovered Edited.adi";
    const auto editedResult = backup::recover(movedTimed, recoveredEdited);
    check(editedResult.ok && editedResult.warning.find("changed") != std::string::npos &&
              editedResult.warning.find("Vocal-01.wav") != std::string::npos,
          "moved backup: recovering an externally edited relocated recording warns and succeeds");
    if (auto reopened = editedResult.ok ? Store::open(recoveredEdited, error, true) : nullptr) {
        const auto row = media::mediaRow(reopened->db(), 10);
        check(row.at("rel_path") == "Samples/Recorded/Vocal-01.wav" && row.at("abs_path_hint").is_null(),
              "moved backup: externally edited relocated recording rebinds rel_path instead of keeping a dead hint");
    } else {
        check(false, "moved backup: open recovered edited backup");
    }
}

void changedLocalMediaWarnsOnSave() {
    const auto retag = [](const fs::path& file) {
        std::ofstream out(file, std::ios::binary | std::ios::app);
        out << "LIST";
        return out.good();
    };
    const auto namesTake = [](const StoreFileResult& res) {
        return res.ok && res.warning.find("changed") != std::string::npos &&
               res.warning.find("take.wav") != std::string::npos;
    };
    {
        Fixture f("Samples/Recorded/take.wav");
        check(retag(f.folder / "Samples/Recorded/take.wav"), "changed local media: alter in-project recording");
        check(namesTake(f.store->saveCopy(f.folder / "Sibling.adi")),
              "changed local media: Save a Copy beside the song names the changed file");
        check(namesTake(f.store->saveCopy(f.target("other-copy"))),
              "changed local media: Save a Copy to another folder names the changed file");
        const auto backup = Store::writeProjectBackup(f.source, 1'800'000'000'000'000);
        check(backup.ok && backup.warning.empty(),
              "changed local media: timed backup stays silent so backup rotation continues");
        check(namesTake(f.store->saveAs(f.target("other-save-as"))),
              "changed local media: Save As names the changed in-project file");
    }
    {
        Fixture f("Samples/Recorded/take.wav", true);
        check(retag(f.folder / "Samples/Recorded/take.wav"), "changed local media: alter untitled recording");
        check(namesTake(f.store->saveUntitledAs(f.target("first-save", "Named.adi"))),
              "changed local media: First Save names the changed in-project file");
    }
}
}

int main(int argc, char** argv) {
    try {
        const bool mappedOnly = argc == 2 && std::string_view(argv[1]) == "--mapped-backup-only";
        if (!mappedOnly) exportFileOperations();
        if (mappedOnly) {
            backupWithProjectAudio(true);
        } else if (argc != 2 || std::string_view(argv[1]) != "--export-file-gate-only") {
            backupWithProjectAudio(false);
            projectTemplates();
            untitledTemplateMedia();
            projectBackups();
            backupFolderSpelling();
            automaticProjectBackups();
            backupsSucceedOnPreEpochClock();
            backupIndexIntegrity();
            backupsAfterTheClockGoesBack();
            rotationProtectsOnlyThePublishedBackup();
            rotationFollowsProjectEditsAcrossClockChanges();
            backupWhileEditsAreWritten();
            recoveriesAreChecked();
            songInAFolderNamedBackup();
            copiesAndSwitches();
            sessionCopies();
            sharedCopyPrivacy();
            namedSaveAsKeepsMediaReferences();
            collectAfterFolderMove();
            writesAfterFolderReplacement();
            refusalsAndMissingMedia();
            readOnlySource();
            writeProtectedSource();
            historyBranches();
            pendingRedoCopy();
            symlinkedDestination();
            checkpointRelocation();
            networkMediaBesideTheSong();
            unknownMajorAndReaders();
            failedFirstSaveRollsBackPublishedMedia();
            stagedFileSaves();
            firstSaveRetryKeepsPublishedAudio();
            movedSongBackupRecoveryReachesRecordedMedia();
            changedLocalMediaWarnsOnSave();
        }
    } catch (const std::exception& error) {
        check(false, error.what());
    }
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
