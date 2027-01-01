// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/clip_commands.hpp"
#include "adi/media/collect_export.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/blake3.hpp"
#include "adi/store.hpp"
#include "adi/project_backup.hpp"
#include "adi/digest.hpp"
#include "adi/check.hpp"
#include "adi/history.hpp"
#include "adi/take_lane_ops.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"
#include "older_minor_fixture.hpp"
#include "chain_mix_fixture.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <miniz.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#if !defined(_WIN32)
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#if defined(__linux__)
namespace adi::media::detail { extern thread_local std::string testNetworkMount; }
#endif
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
        const auto path = temp.path() / media::pathFromUtf8(file); fs::create_directories(path.parent_path()); write(path, data);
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
    for (const auto phase : {ArchivePhase::Snapshot, ArchivePhase::CollectMedia,
                             ArchivePhase::WriteArchive, ArchivePhase::Publish}) {
        std::stop_source stop;
        bool sawBoundary = false;
        const auto result = media::collectExport(f.store->path(), output, {stop.get_token(),
            [&](media::ArchiveProgress progress) {
                if (progress.phase != phase ||
                    (phase == ArchivePhase::WriteArchive && progress.entriesWritten == 0)) return;
                sawBoundary = true;
                stop.request_stop();
            }});
        check(sawBoundary && result.cancelled && !result.ok && !fs::exists(output),
              "cancellation at a worker boundary publishes no archive");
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
bool resolves(Store& store,std::int64_t id) {
    std::string error;
    return !media::resolveMedia(media::projectFolder(store),media::mediaRow(store.db(),id),error).empty();
}
void networkSourceAliases() {
    using Action = media::NetworkMediaAction;
    const fs::path mapped = R"(Z:\Song)", referral = R"(\\domain\music\Song)";
    const fs::path physical = R"(\\storage\audio\Song)", sample = R"(\\storage\audio\Library\take.wav)";
    const fs::path elsewhere = R"(\\storage\other\Song)", foreign = R"(\\storage\other\take.wav)";
    const fs::path local = "local";
    check(media::networkMediaAction(mapped, physical, sample, local) == Action::Copy,
          "a mapped project can copy a file from its physical share");
    check(media::networkMediaAction(referral, physical, sample, local) == Action::Copy,
          "a project reached through a referral can copy its authorized media");
    check(media::networkMediaAction(mapped, physical, sample, physical) == Action::Link,
          "a destination on the physical share can keep the link");
    check(media::networkMediaAction(referral, physical, foreign, elsewhere) == Action::Refuse &&
              media::networkMediaAction(mapped, physical, foreign, local) == Action::Refuse,
          "the destination cannot authorize a source link to another share");
}
void networkMissingFile() {
#if defined(__linux__)
    Fixture f;
    test::TempDirectory local{"collect_export", "missing"};
    f.add("audio/take.wav", "a take", 1);
    const auto take = f.temp.path() / "audio" / "take.wav";
    fs::remove(take);
    fs::create_symlink(take.filename(), take);
    struct Reset { ~Reset() { media::detail::testNetworkMount.clear(); } } reset;
    media::detail::testNetworkMount = media::pathUtf8(fs::canonical(f.temp.path()));
    const auto target = local.path() / "Copy.adi";
    const auto result = f.store->saveCopy(target);
    check(result.ok && fs::is_regular_file(target) && fs::is_symlink(take),
          "a looping link to missing media does not prevent saving the rest of a network project");
#endif
}
void networkFirstSave() {
#if defined(__linux__)
    Fixture f;
    test::TempDirectory local{"collect_export", "first"};
    const auto folder = f.temp.path() / "Untitled";
    fs::create_directory(folder);
    const auto song = folder / "Untitled.adi";
    StoreError error{};
    f.store = Store::createEmpty(song, error);
    if (!f.store) throw std::runtime_error("prepare a private network project");
    f.store->db().exec("INSERT INTO project(id,name) VALUES(1,'Untitled')");
    f.add("Untitled/audio/take.wav", "a take", 1);
    const auto target = local.path() / "First.adi";
    fs::create_directory(local.path() / "audio");
    const auto audio = local.path() / "audio" / "take.wav";
    write(audio, "a take");
    struct Reset { ~Reset() { media::detail::testNetworkMount.clear(); } } reset;
    media::detail::testNetworkMount = media::pathUtf8(fs::canonical(f.temp.path()));
    const auto result = f.store->saveUntitledAs(target);
    f.store->finishUntitledSave();
    check(result.ok && result.warning.find("durability") == std::string::npos && !fs::exists(song) &&
              resolves(*f.store, 1) && read(audio) == "a take" && !fs::exists(audio.parent_path() / "take (2).wav"),
          "first save can reuse matching audio without reporting a failed flush or retaining the unnamed song");
#endif
}
void networkSongToLocal() {
#if defined(__linux__)
    Fixture f;
    test::TempDirectory local{"collect_export", "local"};
    const auto share = f.temp.path();
    fs::create_directory(share / "Song");
    const auto song = share / "Song" / "Music.adi";
    if (!f.store->saveAs(song).ok) throw std::runtime_error("prepare network song");
    struct Reset { ~Reset() { media::detail::testNetworkMount.clear(); } } reset;
    media::detail::testNetworkMount = media::pathUtf8(fs::canonical(share));
    f.add("Song/audio/kick.wav", "project", 1);
    f.add("Library/kick.wav", "library", 2);
    const auto target = [&](const char* folder) {
        fs::create_directory(local.path() / folder);
        return local.path() / folder / "Music.adi";
    };
    const auto plays = [](const fs::path& path) {
        StoreError error{};
        auto opened = Store::open(path, error, true);
        return opened && resolves(*opened, 1) && resolves(*opened, 2);
    };
    std::string error;
    check(resolves(*f.store, 2) && !media::pathAllowedFromProject(local.path(), share / "Library/kick.wav",
          media::pathUtf8(share / "Library/kick.wav"), error), "the share is accessible only from its own project");
    backup::Job job;
    if (!backup::prepare(*f.store, 1700000000000000LL, job).ok) throw std::runtime_error("prepare backup");
    const auto backed = backup::write(job);
    check(backed.file.ok && !fs::exists(backed.path.parent_path() / "audio"), "a same-share backup keeps links");
    const auto recovery = target("Recovered");
    check(backed.file.ok && backup::recover(backed.path, recovery).ok && plays(recovery),
          "a recovered local project can read both network samples");
    const auto archive = local.path() / "Song.zip";
    const auto exported = media::collectExport(song, archive);
    ZipReader zip(archive);
    const auto unpacked = local.path() / "Unpacked";
    check(exported.ok && zip.ready && zip.extract(unpacked) && plays(unpacked / "Music.adi"),
          "a collected ZIP from a network song plays locally");
    const auto copy = target("Copy");
    check(f.store->saveCopy(copy).ok && plays(copy), "a local copy plays both same-name network samples");
    const auto saved = target("Saved");
    check(f.store->saveAs(saved).ok && resolves(*f.store, 1) && resolves(*f.store, 2) &&
              read(share / "Song/audio/kick.wav") == "project" && read(share / "Library/kick.wav") == "library",
          "Save As brings both samples along and preserves the network originals");
#endif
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
void collectActiveAndHistory() {
    Fixture f;f.add("external/current.bin","current data",1);
    f.add("external/undo.bin","undo data",2);
    OpRequest unlink;unlink.opType="media.unlink";unlink.payload={{"id",2}};
    check(OpJournal(*f.store).commit(unlink).ok,"unlink fixture keeps its inverse's media row");
    History history(*f.store);
    f.add("external/branch.bin","inactive branch data",3);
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
    fs::remove_all(f.temp.path()/"external");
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
    Fixture f;f.add("a.bin","first",1);f.add("b.bin","second",2);
    const auto before=digestProject(*f.store).text;
    const auto a=media::mediaRow(f.store->db(),1),b=media::mediaRow(f.store->db(),2);
    const bool missingB=a.at("hash_blake3").get<std::string>()<b.at("hash_blake3").get<std::string>();
    const auto missing=f.temp.path()/(missingB?"b.bin":"a.bin");
    fs::remove(missing);
    const auto missingResult=f.store->collectAllAndSave();
    check(!missingResult.ok,"a missing asset aborts collection");
    check(digestProject(*f.store).text==before,"failed collection leaves all rows and captured paths unchanged");
    check(!fs::exists(f.temp.path()/"audio"),"a missing sample fails before collection publishes any files");
    write(missing,missingB?"second":"first");
    const auto audioFolder = f.temp.path()/"audio";
    fs::create_directory(audioFolder);
    const auto unrelated = audioFolder/"unrelated.bin";
    write(unrelated,"already in the project");
    f.store->db().exec("CREATE TRIGGER refuse_collection BEFORE UPDATE OF rel_path ON media_files BEGIN SELECT RAISE(ABORT,'injected update failure'); END");
    const auto sqlResult=f.store->collectAllAndSave();
    check(!sqlResult.ok && sqlResult.error.find("injected update failure") != std::string::npos &&
          sqlResult.warning.empty() && read(unrelated)=="already in the project" &&
          std::distance(fs::directory_iterator(audioFolder),fs::directory_iterator{})==1,
          "SQL failure after copying removes only the files published by collection");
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
          read(unrelated)=="already in the project" &&
          std::distance(fs::directory_iterator(audioFolder),fs::directory_iterator{})==4,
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
    Fixture f;f.add("original.bin","relinked bytes",8);
    write(f.temp.path()/"moved.bin","relinked bytes");
    check(media::relinkMedia(*f.store,8,"moved.bin").ok,"collection relink fixture");
    check(f.store->collectAllAndSave().ok,"collection rewrites both captured relink paths");
    fs::remove(f.temp.path()/"original.bin");fs::remove(f.temp.path()/"moved.bin");
    History history(*f.store);
    check(history.undo().ok && resolves(*f.store,8),"collected relink inverse resolves without its original source");
    check(history.redo().ok && resolves(*f.store,8),"collected relink forward path stays portable");
}
void collectKeptAudio() {
    Fixture f;
    const std::string bytes = "owned freeze";
    const auto hash = media::blake3Bytes(std::as_bytes(std::span(bytes))).hex;
    f.add("freeze-" + hash + ".wav", bytes, 1);
    f.add("Samples/Recorded/Take.wav", "owned recording", 2);
    check(f.store->collectAllAndSave().ok && !fs::exists(f.temp.path() / "audio") &&
              resolves(*f.store, 1) && resolves(*f.store, 2),
          "PD-17: Collect keeps a freeze and a recorded take at their current locations");
}
void outsideArchive() {
    Fixture f;
    adi::test::TempDirectory library{"collect_export", "outside"};
    const auto file = library.path() / "Library hit.bin";
    write(file, "external sample");
    check(media::importMedia(*f.store, file, 7, 1).ok, "PD-17: external archive fixture");
    const auto shared = f.store->saveCopy(f.temp.path() / "share.adi");
    check(shared.ok && shared.warning.find("Library hit.bin") != std::string::npos,
          "PD-17: Save a Copy names files used in place");
    check(History(*f.store).undo().ok, "PD-17: retain the outside sample for Redo");
    const auto archive = f.store->collectAndExport(f.temp.path() / "all.zip", true);
    const auto current = f.store->collectAndExport(f.temp.path() / "current.zip", false);
    check(archive.ok && archive.warning.find("Library hit.bin") != std::string::npos &&
              current.ok && current.warning.find("Library hit.bin") == std::string::npos,
          "PD-17: export names exactly the outside files in the selected history");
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
    std::vector<std::string> mediaTriggers;
    if (upgraded) {
        SQLite::Statement q(db, "SELECT sql FROM sqlite_master WHERE type='trigger' AND name IN "
                                "('media_never_embedded_insert','media_never_embedded_update','media_blobs_forbidden')");
        while (q.executeStep()) mediaTriggers.push_back(q.getColumn(0).getString());
    }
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
    adi::test::dropObjectsAddedAfter(db, 1);
    db.exec(upgraded ? "PRAGMA user_version=1001" : "PRAGMA user_version=1000");
    for (const auto& sql : mediaTriggers) db.exec(sql);
}
void extractAfterMove() {
#if !defined(_WIN32)
    Fixture f;
    const auto folder = f.temp.path() / "Open";
    fs::create_directory(folder);
    if (!f.store->saveAs(folder / "Song.adi").ok) throw std::runtime_error("extraction fixture");
    legacy(f, false);
    const auto state = digestProject(*f.store).text;
    fs::rename(folder, f.temp.path() / "Moved");
    const auto result = media::extractMedia(*f.store);
    check(!result.ok && !fs::exists(folder) && digestProject(*f.store).text == state,
          "extracting embedded media cannot recreate a moved folder or remove its chunks");
#endif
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
    check(extracted.warning.empty() && fs::is_empty(f.temp.path() / "audio"), "failed extraction removes first newly published file");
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
        if(extracting)legacy(f,true);else f.add("source.bin","original owned bytes",10);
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
        check(!warning.empty(),"rollback explicitly reports retained or changed public media");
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
    auto wrongHigh=*published.identity;wrongHigh.fileHigh^=1;
    check(media::removePublishedFile(target,wrongHigh)==std::errc::state_not_recoverable && read(target)=="owned bytes",
          "rollback rejects an expected identity differing only in the high file half");
    auto wrongVolume=*published.identity;wrongVolume.volume^=0x100000000ULL;
    check(media::removePublishedFile(target,wrongVolume)==std::errc::state_not_recoverable && read(target)=="owned bytes",
          "rollback rejects an expected identity differing only in upper volume bits");
#if defined(_WIN32)
    {std::ifstream reader(target,std::ios::binary);
        check(reader.good() && media::removePublishedFile(target,*published.identity) && read(target)=="owned bytes",
              "busy publication is retained instead of falling back to pathname deletion");}
#endif
    // Keep the original inode alive so a new object cannot be given its identity by the filesystem.
    const auto linked=f.temp.path()/"linked.bin";
    fs::create_hard_link(target,linked);
    check(!media::removePublishedFile(target,*published.identity) && !fs::exists(target) && read(linked)=="owned bytes",
          "rollback removes the expected publication and leaves any other link intact");
    check(!media::removePublishedFile(target,*published.identity),"already absent publication is clean");
    write(target,"another object");
    check(media::removePublishedFile(target,*published.identity)==std::errc::state_not_recoverable &&
          read(target)=="another object", "different object at the published path survives");
    fs::remove(target);fs::create_directory(target);write(target/"keep","directory content");
    check(media::removePublishedFile(target,*published.identity) && read(target/"keep")=="directory content","directory replacement and its contents survive");
    fs::remove(target/"keep");fs::remove(target);
    std::error_code linkError;
    fs::create_symlink(linked,target,linkError);
    if(linkError) {
#if defined(_WIN32)
        std::printf("SKIP rollback symlink fixture unavailable: %s\n",linkError.message().c_str());
#else
        check(false,"symlink fixture is available");
#endif
    } else {
        check(media::removePublishedFile(target,*published.identity) && fs::is_symlink(fs::symlink_status(target)) &&
              read(linked)=="owned bytes", "a symbolic link to the expected inode and its referent survive");
    }
}
void exportRackSwitches() {
    test::TempDirectory temp{"collect_export", "rack"};
    std::string error;
    auto document = ui::ProjectDocument::open(temp.path() / "rack.adi", true, {}, error);
    check(document != nullptr, "open Rack export project");
    if (!document) return;
    auto& store = document->store();
    test::installRackAutoSelect(store);
    store.db().exec(
        "INSERT INTO device_chains(id,track_id) VALUES(70,4);"
        "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(80,70,'FX',1,'audio_effect');"
        "INSERT INTO rack_auto_select(device_id,enabled) VALUES(80,0)");
    check(document->synchronise(), "publish Rack for Collect and Export");
    const auto head = History(store).head();
    const auto enabled = [](Store& song) {
        return song.db().execAndGet("SELECT enabled FROM rack_auto_select WHERE device_id=80").getInt();
    };
    for (bool history : {false, true}) {
        auto& switches = document->views().rackAutoSelect();
        switches.set(80, true);
        ui::ProjectDocument::ExportJob job;
        const auto zip = temp.path() / (history ? "history.zip" : "share.zip");
        check(document->prepareCollectAndExport(zip, job, history), "prepare the export with Auto Select enabled");
        switches.set(80, false);
        const auto result = ui::ProjectDocument::runCollectAndExport(job);
        if (!result.ok) std::printf("Collect and Export: %s\n", result.error.c_str());
        const auto folder = temp.path() / (history ? "history" : "share");
        ZipReader archive(zip);
        check(result.ok && archive.ready && archive.extract(folder), "extract the exported Rack project");
        StoreError opened{};
        auto copy = Store::open(folder / "rack.adi", opened, true);
        check(copy && enabled(*copy) == 1, "SC-744: archive has the Auto Select switch from export preparation");
        check(enabled(store) == 0 && History(store).head() == head,
              "SC-744: exporting an unsaved switch leaves the open project and history untouched");
    }
}

void documentRollbackWarning() {
    Fixture f;f.add("source.bin","document-owned bytes",10);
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
    check(!document->warning().empty() && document->error().find(document->warning())!=std::string::npos,
          "document failure text exposes the retained-media warning consumed by the window");
    check(read(abort.target)=="later writer's replacement" && digestProject(document->store()).text==before,
          "document failure preserves replacement and project rows");
    db.exec("DROP TRIGGER replace_before_rollback");
    check(sqlite3_create_function_v2(db.getHandle(),"replace_and_abort",1,SQLITE_UTF8,nullptr,nullptr,nullptr,nullptr,nullptr)==SQLITE_OK,
          "remove document SQL replacement fixture");
}
#if !defined(_WIN32)
struct InodeReuseAbort {
    fs::path folder, target;
    bool reused = false;
    static void run(sqlite3_context* sql, int argc, sqlite3_value** argv) noexcept {
        auto& self = *static_cast<InodeReuseAbort*>(sqlite3_user_data(sql));
        try {
            if (argc != 1 || sqlite3_value_type(argv[0]) != SQLITE_TEXT)
                throw std::runtime_error("missing collected path");
            self.target = self.folder / media::pathFromUtf8(reinterpret_cast<const char*>(sqlite3_value_text(argv[0])));
            struct stat before{};
            if (::lstat(self.target.c_str(), &before) != 0) throw std::runtime_error("stat collected target");
            std::error_code ec;
            fs::remove(self.target, ec);
            const auto dir = self.target.parent_path();
            std::vector<fs::path> probes;
            fs::path matched;
            for (int i = 0; i < 64; ++i) {
                const auto probe = dir / (".inode-probe-" + std::to_string(i));
                write(probe, "different file reusing inode");
                struct stat st{};
                if (::lstat(probe.c_str(), &st) == 0 && st.st_dev == before.st_dev && st.st_ino == before.st_ino) {
                    matched = probe;
                    break;
                }
                probes.push_back(probe);
            }
            if (!matched.empty()) fs::rename(matched, self.target, ec);
            for (const auto& probe : probes) fs::remove(probe, ec);
            struct stat after{};
            self.reused = !matched.empty() && ::lstat(self.target.c_str(), &after) == 0 &&
                          after.st_dev == before.st_dev && after.st_ino == before.st_ino;
            sqlite3_result_error(sql, "intentional SQL abort after inode reuse", -1);
        } catch (const std::exception& error) {
            sqlite3_result_error(sql, error.what(), -1);
        }
    }
};
void inodeReuseDuringCollectRollback() {
    bool exercised = false;
    for (int attempt = 0; attempt < 50 && !exercised; ++attempt) {
        Fixture f;
        f.add("source.bin", "original owned bytes " + std::to_string(attempt), 10);
        InodeReuseAbort abort;
        abort.folder = f.temp.path();
        auto& db = f.store->db();
        if (sqlite3_create_function_v2(db.getHandle(), "reuse_and_abort", 1, SQLITE_UTF8, &abort,
                                       &InodeReuseAbort::run, nullptr, nullptr, nullptr) != SQLITE_OK) {
            check(false, "install inode-reuse SQL fixture");
            return;
        }
        db.exec("CREATE TEMP TRIGGER reuse_before_rollback BEFORE UPDATE OF rel_path ON media_files "
                "WHEN NEW.id=10 BEGIN SELECT reuse_and_abort(NEW.rel_path); END");
        const auto result = f.store->collectAllAndSave();
        db.exec("DROP TRIGGER reuse_before_rollback");
        (void)sqlite3_create_function_v2(db.getHandle(), "reuse_and_abort", 1, SQLITE_UTF8, nullptr,
                                         nullptr, nullptr, nullptr, nullptr);
        if (!abort.reused) continue;
        exercised = true;
        check(!result.ok && !result.warning.empty(),
              "collect rollback reports retained file when a recreated file reused the published inode");
        check(fs::exists(abort.target) && read(abort.target) == "different file reusing inode",
              "collect rollback preserves a different file recreated under the same inode");
        bool leftoverRollback = false;
        for (const auto& entry : fs::directory_iterator(abort.target.parent_path()))
            if (media::pathUtf8(entry.path().filename()).starts_with(".adi-rollback-"))
                leftoverRollback = true;
        check(!leftoverRollback, "refused inode-reuse rollback leaves no sibling rollback directory behind");
    }
    if (!exercised)
        std::printf("NOTE: this filesystem did not reuse the freed inode; DF-E121 collect inode test not exercised\n");
}
#endif
fs::path swapSavedPath;
bool swapWithSymlink = false;
std::error_code swapAfterRenameHook(const fs::path& source, const fs::path& dest) {
    std::error_code ec;
    fs::rename(source, dest, ec);
    if (ec) return ec;
    fs::rename(dest, swapSavedPath, ec);
    if (ec) return ec;
    if (swapWithSymlink) {
        fs::create_symlink(swapSavedPath, dest, ec);
        return ec;
    }
    write(dest, "swapped replacement");
    return {};
}
void swapAfterRenameIsRefused() {
    {
        Fixture f;
        const auto staged = f.temp.path() / "swap-stage";
        const auto target = f.temp.path() / "swap-target";
        const auto saved = f.temp.path() / "swap-saved";
        swapSavedPath = saved;
        swapWithSymlink = false;
        write(staged, "original bytes");
        media::PublishHooks hooks;
        hooks.rename = swapAfterRenameHook;
        const auto result = media::publishFile(staged, target, hooks, media::PublishPolicy::AtomicOnly);
        check(result.status == media::PublishStatus::failed,
              "a regular file swapped in after the rename is not accepted as published");
        check(read(target) == "swapped replacement" && read(saved) == "original bytes",
              "swap after rename leaves both the swapped file and the original bytes intact");
    }
#if !defined(_WIN32)
    {
        Fixture f;
        const auto staged = f.temp.path() / "sym-stage";
        const auto target = f.temp.path() / "sym-target";
        const auto saved = f.temp.path() / "sym-saved";
        swapSavedPath = saved;
        swapWithSymlink = true;
        write(staged, "original symlink target");
        media::PublishHooks hooks;
        hooks.rename = swapAfterRenameHook;
        const auto result = media::publishFile(staged, target, hooks, media::PublishPolicy::AtomicOnly);
        check(result.status == media::PublishStatus::failed,
              "a symlink swapped in after the rename (even pointing to the moved original) is not accepted as published");
        check(fs::is_symlink(fs::symlink_status(target)) && read(saved) == "original symlink target",
              "symlink swap after rename preserves both symlink and referent");
    }
#endif
}
#if !defined(_WIN32)
void collectUnderLowFdLimit() {
    struct rlimit original{};
    if (::getrlimit(RLIMIT_NOFILE, &original) != 0) {
        check(false, "read RLIMIT_NOFILE");
        return;
    }
    constexpr int count = 80;
    constexpr rlim_t lowLimit = 64;
    struct LimitGuard {
        struct rlimit saved;
        bool active = false;
        ~LimitGuard() { if (active) (void)::setrlimit(RLIMIT_NOFILE, &saved); }
    } guard{original, false};
    // Prepare the 80-file fixtures before lowering RLIMIT_NOFILE, then lower
    // below the file count for Collect and Save (both success and rollback).
    auto prepareFixture = [&](Fixture& f) {
        for (int i = 0; i < count; ++i)
            f.add("src/clip-" + std::to_string(i) + ".wav", "audio payload " + std::to_string(i), 100 + i);
    };
    Fixture okFixture;
    prepareFixture(okFixture);
    Fixture rollbackFixture;
    prepareFixture(rollbackFixture);
    if (original.rlim_cur > lowLimit) {
        struct rlimit lowered = original;
        lowered.rlim_cur = lowLimit;
        if (::setrlimit(RLIMIT_NOFILE, &lowered) == 0) guard.active = true;
    }
    const auto collected = okFixture.store->collectAllAndSave();
    check(collected.ok, "large Collect and Save (80 files) succeeds under a 64-fd limit");
    // Also exercise full 80-file rollback under the same 64-fd limit.
    auto& db = rollbackFixture.store->db();
    db.exec("CREATE TEMP TRIGGER fail_after_collect BEFORE UPDATE OF rel_path ON media_files "
            "WHEN NEW.id=100 BEGIN SELECT RAISE(ABORT, 'intentional rollback under low fd limit'); END");
    const auto failed = rollbackFixture.store->collectAllAndSave();
    db.exec("DROP TRIGGER fail_after_collect");
    check(!failed.ok && failed.warning.empty() && fs::is_empty(rollbackFixture.temp.path() / "audio"),
          "large Collect and Save rollback (80 files) cleans every published file under a 64-fd limit");
}
void digestRemovalAndFifo() {
    adi::test::TempDirectory temp{"collect_export", "digest-fifo"};
    const auto owned = temp.path() / "owned.wav";
    write(owned, "published payload");
    std::error_code idError;
    const auto id = media::readFileIdentity(owned, idError);
    const auto digest = media::blake3FileNoBlock(owned);
    check(id && digest && !digest.hex.empty(), "blake3FileNoBlock hashes a regular file");
    if (!id || !digest) return;

    const std::string wrongDigest(64, '0');
    check(media::removePublishedFile(owned, *id, "") == std::errc::state_not_recoverable && fs::exists(owned),
          "3-arg removePublishedFile refuses an empty digest on POSIX");
    check(media::removePublishedFile(owned, *id, wrongDigest) == std::errc::state_not_recoverable &&
              read(owned) == "published payload",
          "3-arg removePublishedFile refuses a digest mismatch even with matching identity");
    bool leftoverRollback = false;
    for (const auto& entry : fs::directory_iterator(temp.path()))
        if (media::pathUtf8(entry.path().filename()).starts_with(".adi-rollback-"))
            leftoverRollback = true;
    check(!leftoverRollback, "digest mismatch refusal creates no rollback directory");

    const auto linkPath = temp.path() / "link.wav";
    fs::create_symlink(owned, linkPath);
    check(media::removePublishedFile(linkPath, *id, digest.hex) == std::errc::state_not_recoverable &&
              fs::is_symlink(fs::symlink_status(linkPath)) && read(owned) == "published payload",
          "3-arg removePublishedFile refuses a symlink even when its referent matches identity and digest");
    check(!media::blake3FileNoBlock(linkPath), "blake3FileNoBlock refuses a symlink");
    fs::remove(linkPath);

    check(!media::removePublishedFile(owned, *id, digest.hex) && !fs::exists(owned),
          "3-arg removePublishedFile removes a regular file when identity and digest both match");

    // FIFO: pass the FIFO's actual (st_dev, st_ino) inside a forked child with a
    // 2-second SIGALRM watchdog so removing O_NONBLOCK causes a deterministic failure.
    const auto fifo = temp.path() / "named.pipe";
    if (::mkfifo(fifo.c_str(), 0600) != 0) {
        check(false, "create FIFO fixture");
        return;
    }
    struct stat fifoStat{};
    if (::lstat(fifo.c_str(), &fifoStat) != 0 || !S_ISFIFO(fifoStat.st_mode)) {
        check(false, "stat FIFO fixture");
        return;
    }
    const media::FileIdentity fifoId{static_cast<std::uint64_t>(fifoStat.st_dev),
                                     static_cast<std::uint64_t>(fifoStat.st_ino)};
    const pid_t child = ::fork();
    if (child == 0) {
        ::alarm(2);
        const auto hash = media::blake3FileNoBlock(fifo);
        if (hash || hash.error != media::HashError::open) ::_exit(10);
        const auto removed = media::removePublishedFile(fifo, fifoId, wrongDigest);
        if (removed != std::errc::state_not_recoverable) ::_exit(11);
        ::_exit(0);
    }
    int status = 0;
    const bool waited = child > 0 && ::waitpid(child, &status, 0) == child;
    struct stat afterFifo{};
    const bool fifoIntact = ::lstat(fifo.c_str(), &afterFifo) == 0 && S_ISFIFO(afterFifo.st_mode);
    check(waited && WIFEXITED(status) && WEXITSTATUS(status) == 0 && fifoIntact,
          "FIFO is refused without blocking by both blake3FileNoBlock and 3-arg removePublishedFile");
}
#endif
void longNonAsciiCollectExport() {
    adi::test::TempDirectory temp{"collect_export", "long_unicode"};
    std::string longCjk;
    for (int i = 0; i < 61; ++i)
        longCjk += "\xE9\x9F\xB3"; // 61 * 3 = 183 UTF-8 bytes (> 180)
    const auto prefix = longCjk.substr(0, 58 * 3);
    using media::detail::portableFilename;
    const auto ascii = std::string(174, 'z');
    check(portableFilename(ascii + "\xF0\x9F\x8E\xB5.wav", "x.bin") == ascii + ".wav",
          "a four-byte character crossing the limit is dropped whole");
    check(portableFilename("conin$.wav", "x.bin") == "_conin$.wav" &&
              portableFilename("CONOUT$.WAV", "x.bin") == "_CONOUT$.WAV" &&
              portableFilename("Lpt1 .wav", "x.bin") == "_Lpt1 .wav",
          "reserved stems stay portable with case changes and spaces");
    const auto reserved = "CON.x" + longCjk + ".wav";
    const auto escaped = portableFilename(reserved, "x.bin");
    check(escaped.starts_with("_CON.") && escaped.ends_with(".wav") && escaped.size() <= 180,
          "escaping a reserved name stays within the byte limit");
    const auto songPath = temp.path() / media::pathFromUtf8(longCjk + ".adi");
    StoreError error;
    auto store = Store::createEmpty(songPath, error);
    check(store != nullptr, "create song with >180 UTF-8 byte CJK filename");
    if (!store)
        return;
    store->db().exec("INSERT INTO project(id,name) VALUES(1,'LongUnicode')");
    const std::string sampleName = longCjk + ".wav";
    const auto samplePath = temp.path() / media::pathFromUtf8(sampleName);
    {
        constexpr std::array<float, 4> samples{0.0f, 0.25f, -0.5f, 0.0f};
        audio::WavWriter writer(samplePath, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    }
    const auto payload = read(samplePath);
    const auto imported = media::importMedia(*store, samplePath, 1, 123);
    if (!imported.ok) std::printf("long sample import: %s\n", imported.error.c_str());
    check(imported.ok, "import sample with >180 UTF-8 byte CJK filename");

    const auto zip = temp.path() / "exported.zip";
    const auto res = media::collectExport(songPath, zip);
    check(res.ok, "collectExport succeeds for >180 UTF-8 byte CJK song and sample names");
    const auto truncatedSample = media::detail::portableFilename(sampleName, "media-1.wav");
    check(truncatedSample == prefix + ".wav",
          "portableFilename truncates >180-byte CJK sample cleanly while preserving .wav");
    ZipReader archive(zip);
    const auto extracted = temp.path() / "out";
    const bool unpacked = archive.ready && archive.extract(extracted);
    check(unpacked, "extract archive with long CJK names");
    if (!unpacked) return;
    fs::path foundAdi, foundWav;
    bool sawBin = false;
    for (const auto& entry : fs::recursive_directory_iterator(extracted)) {
        if (!entry.is_regular_file())
            continue;
        const auto name = media::pathUtf8(entry.path().filename());
        if (name.ends_with(".adi"))
            foundAdi = entry.path();
        if (name.ends_with(".wav"))
            foundWav = entry.path();
        if (name.ends_with(".bin"))
            sawBin = true;
    }
    check(!foundAdi.empty() && !foundWav.empty() && !sawBin &&
              media::pathUtf8(foundAdi.filename()) == prefix + ".adi" &&
              media::pathUtf8(foundWav.filename()) == prefix + ".wav" && read(foundWav) == payload,
          "archive keeps the longest whole CJK prefix, both extensions and the original sample bytes");
    if (!foundAdi.empty()) {
        auto reopened = Store::open(foundAdi, error, true);
        check(reopened != nullptr && checkProject(*reopened, true).clean(),
              "extracted long-CJK .adi song opens and passes project integrity check");
    }
}
}
int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        networkSourceAliases();
        networkMissingFile();
        networkFirstSave();
        networkSongToLocal();
        extractAfterMove();
        exportRackSwitches();
        publication(); collection(); collectionCancellation(); collectTakeLaneMedia(); collectActiveAndHistory();
        collectionRefusals(); collectRelink(); collectKeptAudio(); outsideArchive(); exportHistory(); linkedOutputFolder(); extraction(false); extraction(true);
        resolution(); rollbackAndCli(); replacementDuringRollback(); ownedPublicationRemoval(); documentRollbackWarning();
#if !defined(_WIN32)
        inodeReuseDuringCollectRollback();
#endif
        swapAfterRenameIsRefused();
        longNonAsciiCollectExport();
#if !defined(_WIN32)
        collectUnderLowFdLimit();
        digestRemovalAndFifo();
#endif
    }
    catch (const std::exception& e) { check(false, e.what()); }
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
