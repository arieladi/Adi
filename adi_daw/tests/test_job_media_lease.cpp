// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/media/job_media_lease.hpp"
#include "adi/media/song_trash_dispatch.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/referenced_files.hpp"
#include "adi/render/queue.hpp"
#include "adi/scan_process.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace adi;
using namespace adi::media;
namespace fs = std::filesystem;
int checks = 0;
int failures = 0;
constexpr std::uint32_t admissionDomain = 48129;

void check(bool value, const char* label) {
    ++checks;
    if (value) return;
    ++failures;
    std::printf("FAIL: %s\n", label);
}

void require(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

FileIdentity identityAt(const fs::path& path) {
    std::error_code error;
    const auto identity = readFileIdentity(path, error);
    require(identity.has_value(), "identify fixture file: " + error.message());
    return *identity;
}

JobMediaProtection protection(const fs::path& path) {
    const auto physical = fs::canonical(path);
    const auto identity = identityAt(physical);
    MediaRetirementGuard guard;
    return guard.protection(physical, identity);
}

void admissions() {
    test::TempDirectory directory{"job_media_lease", "admission"};
    const auto root = directory.path();
    const auto source = root / "old.wav";
    const auto other = root / "unrelated.wav";
    const auto missing = root / "late.wav";
    std::ofstream(source) << "old";
    std::ofstream(other) << "unrelated";
    const std::array refs{MediaFileReference{"old.wav", "", "", ""},
                          MediaFileReference{"late.wav", "", "", ""}};
    {
        JobMediaLease admission;
        check(protection(other) == JobMediaProtection::unknown, "an unsampled job blocks retirement");
        admission.publish(root, refs);
        check(protection(source) == JobMediaProtection::held, "the declared source is protected");
        check(protection(other) == JobMediaProtection::clear, "an unrelated existing file is eligible");
        std::ofstream(missing) << "late";
        check(protection(missing) == JobMediaProtection::held, "a declared late-opening path is protected");
        std::error_code error;
        check(!ProjectFileLease::openExclusive(source, error), "the native exclusive source lease is refused");
        const auto hardlink = root / "old-alias.wav";
        fs::create_hard_link(source, hardlink, error);
        if (!error) check(protection(hardlink) == JobMediaProtection::held, "a hard-link alias shares the protected identity");
    }
    check(protection(source) == JobMediaProtection::clear, "ended jobs release their registration");
    std::error_code error;
    check(bool(ProjectFileLease::openExclusive(source, error)), "ended jobs release their native source lease");
}

void physicalAlias() {
    test::TempDirectory directory{"job_media_lease", "alias"};
    const auto root = directory.path();
    fs::create_directories(root / "sub");
    fs::create_directories(root / "target" / "folder");
    const auto lexical = root / "sub" / "tone.wav";
    const auto actual = root / "target" / "tone.wav";
    std::ofstream(lexical) << "wrong";
    std::ofstream(actual) << "correct";
    std::error_code error;
    fs::create_directory_symlink(root / "target" / "folder", root / "sub" / "through", error);
    if (error) return;
    const std::array refs{MediaFileReference{"sub/through/../tone.wav", "", "", ""}};
    const bool followsLink = identityAt(root / refs.front().relativePath) == identityAt(actual);
    JobMediaLease lease;
    lease.publish(root, refs);
    check(protection(followsLink ? actual : lexical) == JobMediaProtection::held,
          "dot-dot after a symlink follows the filesystem's playback route");
    check(protection(followsLink ? lexical : actual) == JobMediaProtection::clear,
          "the other interpretation names an unrelated file");
}

struct CaptureFixture {
    test::TempDirectory directory{"job_media_lease", "capture"};
    fs::path old = directory.path() / "old.wav";
    fs::path replacement = directory.path() / "new.wav";
    std::unique_ptr<Store> project;

    CaptureFixture() {
        std::ofstream(old) << "original export input";
        std::ofstream(replacement) << "later export input";
        StoreError error{};
        project = Store::createEmpty(directory.path() / "Song.adi", error);
        require(project != nullptr, "create render project");
        project->db().exec("INSERT INTO project(id,name) VALUES(1,'Song');"
                           "INSERT INTO media_files(id,hash_blake3,rel_path) VALUES(1,'retained','old.wav')");
    }
};

struct ConcurrentEdit {
    SQLite::Database& writer;
    bool attempted = false;
    bool committed = false;
    static int onRow(unsigned, void* context, void* statement, void*) noexcept {
        auto& edit = *static_cast<ConcurrentEdit*>(context);
        const auto* sql = sqlite3_sql(static_cast<sqlite3_stmt*>(statement));
        if (edit.attempted || !sql || !std::string_view(sql).starts_with("SELECT id,rel_path,abs_path_hint")) return 0;
        edit.attempted = true;
        try {
            edit.writer.exec("UPDATE media_files SET rel_path='new.wav' WHERE id=1");
            edit.committed = true;
        } catch (...) {}
        return 0;
    }
};

void captureSameRevision() {
    CaptureFixture f;
    auto& db = f.project->db();
    SQLite::Database writer(pathUtf8(f.project->path()), SQLite::OPEN_READWRITE, 0);
    // Commit a concurrent change while the reference SELECT yields its first
    // row. The same source read transaction must feed the SQLite backup too.
    ConcurrentEdit edit{writer};
    require(sqlite3_trace_v2(db.getHandle(), SQLITE_TRACE_ROW, ConcurrentEdit::onRow, &edit) == SQLITE_OK,
            "install concurrent write probe");
    const auto resetTrace = [&db](SQLite::Database*) { (void)sqlite3_trace_v2(db.getHandle(), 0, nullptr, nullptr); };
    std::unique_ptr<SQLite::Database, decltype(resetTrace)> trace(&db, resetTrace);
    auto pinned = render::PinnedProject::capture(*f.project);
    check(edit.attempted && edit.committed, "another connection committed while the capture read the old pool");
    {
        SQLite::Database image(pathUtf8(pinned->path()), SQLite::OPEN_READONLY);
        check(image.execAndGet("SELECT rel_path FROM media_files WHERE id=1").getString() == "old.wav" &&
              db.execAndGet("SELECT rel_path FROM media_files WHERE id=1").getString() == "new.wav",
              "the pinned copy belongs to the same revision as registered sources");
    }
    auto worker = pinned;
    pinned.reset();
    check(protection(f.old) == JobMediaProtection::held && protection(f.replacement) == JobMediaProtection::clear,
          "a worker reference retains the captured source rather than the new live source");
    std::error_code error;
    check(!ProjectFileLease::openExclusive(f.old, error), "the pinned worker owns the source's native shared lease");
    worker.reset();
    check(protection(f.old) == JobMediaProtection::clear && bool(ProjectFileLease::openExclusive(f.old, error)),
          "the last worker releases the captured source");
}

void refusedAdmission() {
    CaptureFixture f;
    std::error_code error;
    const auto exclusive = ProjectFileLease::openExclusive(f.old, error);
    require(bool(exclusive), "reserve native source before admitting capture");
    bool refused = false;
    try { (void)render::PinnedProject::capture(*f.project); }
    catch (const fs::filesystem_error&) { refused = true; }
    check(refused, "capture refuses a source already reserved for an exclusive move");
    check(protection(f.old) == JobMediaProtection::clear, "failed capture clears its admission flag");
    bool imageLeft = false;
    for (const auto& entry : fs::directory_iterator(f.directory.path()))
        imageLeft = imageLeft || pathUtf8(entry.path().filename()).starts_with(".adi-export-");
    check(!imageLeft, "failed capture cleans its private project image");
}

int probeProjectAdmission(const fs::path& path, bool expectExclusive) {
    StoreError storeError{};
    const auto ordinary = Store::open(path, storeError, true);
    if (!ordinary || ordinary->db().execAndGet("SELECT count(*) FROM media_files").getInt() != 1) return 10;
    const auto* ownerFile = ordinary->boundFileLease();
    if (!ownerFile) return 11;
    std::error_code error;
    const auto exclusive = ProjectJobAdmission::acquire(path, ownerFile->identity(), admissionDomain,
        ProjectJobAdmissionMode::exclusive, error);
    if (expectExclusive) return exclusive ? 0 : 12;
    if (exclusive || !error) return 13;
    const auto shared = ProjectJobAdmission::acquire(path, ownerFile->identity(), admissionDomain,
        ProjectJobAdmissionMode::shared, error);
    return shared ? 0 : 14;
}

bool probeInChild(const fs::path& self, const fs::path& song, bool expectExclusive) {
    const auto result = scan::runProcess(self,
        {"--probe-project-admission", pathUtf8(song), expectExclusive ? "exclusive" : "shared"},
        {std::chrono::seconds(10)});
    return result.succeeded();
}

struct CaptureAdmissionProbe {
    const fs::path& self;
    const fs::path& song;
    bool sawRead = false;
    bool protectedBeforeRead = false;
    static int beforeRead(unsigned, void* context, void* statement, void*) noexcept {
        auto& probe = *static_cast<CaptureAdmissionProbe*>(context);
        const auto* sql = sqlite3_sql(static_cast<sqlite3_stmt*>(statement));
        if (probe.sawRead || !sql || !std::string_view(sql).starts_with("SELECT id,rel_path,abs_path_hint")) return 0;
        probe.sawRead = true;
        try { probe.protectedBeforeRead = probeInChild(probe.self, probe.song, false); }
        catch (...) {}
        return 0;
    }
};

void crossProcessProjectAdmission(const fs::path& self) {
    CaptureFixture f;
    require(f.project->configureSongTrash({"TestVault", MediaRetirementLedger::forStore("tests.job-media-lease", *f.project),
                                          admissionDomain, [](SongTrashRetirementJob) {}}),
            "configure protected song before admitting an ordinary render");
    const auto* ownerFile = f.project->boundFileLease();
    require(ownerFile != nullptr, "capture the live Store's native identity");
    const auto identity = ownerFile->identity();
    const auto song = ownerFile->path();
    check(probeInChild(self, song, true), "a separate process can enter exclusive admission beside ordinary Store handles");
    std::error_code error;
    const auto stale = ProjectJobAdmission::acquire(song, identityAt(f.old), admissionDomain,
        ProjectJobAdmissionMode::exclusive, error);
    check(!stale && bool(error), "an admission cannot be redirected from the Store's bound file identity");
    {
        const auto unread = ProjectJobAdmission::acquire(song, identity, admissionDomain,
            ProjectJobAdmissionMode::shared, error);
        require(bool(unread), "take a shared admission without reading the project");
        check(probeInChild(self, song, false), "a separate process defers retirement while an admitted job has no snapshot");
    }

    auto& db = f.project->db();
    CaptureAdmissionProbe probe{self, song};
    require(sqlite3_trace_v2(db.getHandle(), SQLITE_TRACE_STMT, CaptureAdmissionProbe::beforeRead, &probe) == SQLITE_OK,
            "install the pre-read admission probe");
    const auto resetTrace = [&db](SQLite::Database*) { (void)sqlite3_trace_v2(db.getHandle(), 0, nullptr, nullptr); };
    std::unique_ptr<SQLite::Database, decltype(resetTrace)> trace(&db, resetTrace);
    auto pinned = render::PinnedProject::capture(*f.project);
    check(probe.sawRead && probe.protectedBeforeRead,
          "PinnedProject holds shared admission before its SQLite snapshot read");
    auto retained = pinned;
    pinned.reset();
    check(probeInChild(self, song, false), "retirement still defers across processes while a worker owns the snapshot");
    retained.reset();
    check(probeInChild(self, song, true), "the last pinned holder releases cross-process admission");

    auto retirement = ProjectJobAdmission::acquire(song, identity, admissionDomain,
        ProjectJobAdmissionMode::exclusive, error);
    require(bool(retirement), "reserve retirement while the live Store is still open");
    db.exec("UPDATE project SET name='Ordinary SQLite write' WHERE id=1");
    probe.sawRead = false;
    bool refused = false;
    try { (void)render::PinnedProject::capture(*f.project); }
    catch (const fs::filesystem_error&) { refused = true; }
    check(refused && !probe.sawRead, "exclusive retirement refuses capture before SQLite reads the snapshot");
    bool imageLeft = false;
    for (const auto& entry : fs::directory_iterator(f.directory.path()))
        imageLeft = imageLeft || pathUtf8(entry.path().filename()).starts_with(".adi-export-");
    check(!imageLeft, "an admission failure leaves no private snapshot file");

    trace.reset();
    require(f.project->close(), "close the ordinary Store while retirement is still admitted");
    check(!ProjectFileLease::openExclusive(song, error) && bool(error),
          "admission holds the same song generation after its ordinary Store closes");
    retirement.reset();
    check(bool(ProjectFileLease::openExclusive(song, error)), "ended admission releases the song's replacement gate");
}
} // namespace

template<class Character>
int admissionTestMain(int argc, Character** argv) {
    try {
        if (argc == 4 && fs::path(argv[1]) == "--probe-project-admission")
            return probeProjectAdmission(fs::path(argv[2]), fs::path(argv[3]) == "exclusive");
        admissions();
        physicalAlias();
        captureSameRevision();
        refusedAdmission();
        crossProcessProjectAdmission(fs::absolute(fs::path(argv[0])));
    } catch (const std::exception& error) {
        check(false, error.what());
    }
    std::printf("job media lease: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) { return admissionTestMain(argc, argv); }
#else
int main(int argc, char** argv) { return admissionTestMain(argc, argv); }
#endif
