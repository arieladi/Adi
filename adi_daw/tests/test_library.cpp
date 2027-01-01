// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/library/index.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/ui/library_listing.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <future>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <stop_token>
#include <tuple>
#if !defined(_WIN32)
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#endif
namespace {
using namespace adi;
namespace fs=std::filesystem;
using Json=nlohmann::json;
int checks=0,failures=0;
void check(bool ok,const char* text) { ++checks; if(!ok){++failures;std::printf("FAIL %s\n",text);} }
void write(const fs::path& path,const std::string& bytes) { std::ofstream f(path,std::ios::binary);f<<bytes;f.close();if(!f)throw std::runtime_error("fixture write"); }
struct Fixture {
    test::TempDirectory dir{"library","fixture"};
    fs::path root=dir.path()/"volume";
    std::unique_ptr<library::Index> index;
    library::Volume volume;
    Fixture(bool automatic=false,library::Index::Hasher hasher={}) {
        fs::create_directory(root);std::string error;
        library::MarkerVolumeProvider provider;
        if(!provider.identify(root,volume,error))throw std::runtime_error(error);
        index=library::Index::open(dir.path()/"index.sqlite",error,automatic,std::move(hasher));
        if(!index)throw std::runtime_error(error);
    }
    library::ScanResult scan(){return index->scan(volume);}
    void finish(){index->start();index->waitIdle();}
};
void identityAndScan() {
    Fixture f;std::string error;library::MarkerVolumeProvider provider;library::Volume again;
    check(provider.identify(f.root,again,error)&&again.id==f.volume.id,"volume marker persists across probes");
    check(f.volume.id.size()==32,"identity is random marker, not root path");
    // Measure the write itself. The scanner can be descheduled for an arbitrary
    // interval before it publishes the timestamp, especially on a busy runner.
    const auto unixNs = [] {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
    };
    const auto beforeWrite = unixNs();
    fs::create_directory(f.root/"samples");write(f.root/"samples/a", "alpha");write(f.root/"samples/b","beta");
    const auto afterWrite = unixNs();
    auto scan=f.scan();check(scan.ok&&scan.files==2&&scan.queued==2,"new files enumerated without hashing marker");
    check(f.index->entries().size() == 2 && f.index->entries().front().hash.empty() &&
              f.index->stats().hashed == 0,
          "new files browsable before worker starts");
    const auto initialEntries = f.index->entries();
    const auto stored =
        initialEntries.empty() ? std::int64_t{0} : initialEntries.front().modifiedNs;
    check(stored >= beforeWrite - 5000000000LL && stored <= afterWrite + 5000000000LL,
          "timestamps share the Unix epoch across platforms");
    f.finish();
    check(f.index->stats().hashed == 2 && !f.index->entries().empty() &&
              f.index->entries().front().hash.size() == 64,
          "background worker hashes new rows");
    check(f.index->stats().lowPriority,"worker lowers its own OS priority");
    SQLite::Database observer(media::pathUtf8(f.dir.path()/"index.sqlite"));
    const auto dataVersion=observer.execAndGet("PRAGMA data_version").getInt64();
    scan=f.scan();f.index->waitIdle();
    check(observer.execAndGet("PRAGMA data_version").getInt64()==dataVersion,"unchanged scan performs no database writes");
    check(scan.ok&&scan.unchanged==2&&f.index->stats().hashed==2,"unchanged scan hashes nothing");
    check(f.index->scan(f.volume,"samples/.").ok,"normalized folder spelling is accepted");
    f.index->waitIdle();
    const auto originalEntries = f.index->entries();
    const auto before = originalEntries.empty() ? std::string{} : originalEntries.front().hash;
    const auto moved=f.dir.path()/"different-mount";fs::rename(f.root,moved);f.root=moved;
    check(provider.identify(moved,f.volume,error)&&f.volume.id==again.id,"moved mount preserves volume identity");
    scan=f.scan();f.index->waitIdle();check(scan.ok&&scan.unchanged==2&&f.index->stats().hashed==2,"moved mount rehashes nothing");
    check(!f.index->entries().empty() && f.index->entries().front().hash == before,
          "moving volume preserves content identity");
    auto a=f.root/"samples/a";const auto original=fs::last_write_time(a);
    fs::last_write_time(a,original+std::chrono::seconds(2));scan=f.scan();f.index->waitIdle();
    check(scan.unchanged==2&&f.index->stats().hashed==2,"exactly two seconds is unchanged");
    // FAT rounds odd seconds; four seconds is representable and outside the window.
    fs::last_write_time(a,original+std::chrono::seconds(4));scan=f.scan();f.index->waitIdle();
    check(scan.queued==1&&f.index->stats().hashed==3,"tolerance stays anchored to last hash time");
    write(a,"longer content");fs::last_write_time(a,original+std::chrono::seconds(4));scan=f.scan();f.index->waitIdle();
    check(scan.queued==1&&f.index->stats().hashed==4,"size change rehashes even with same time");
    check(!f.index->scan(f.volume,"..").ok,"scan cannot escape volume");
    fs::remove(a);scan=f.index->scan(f.volume,"samples");f.index->waitIdle();
    check(scan.ok && !f.index->entries().empty() && !f.index->entries().front().present,
          "successful scoped scan marks absent file missing");
    f.index->cancel();f.index.reset();f.index=library::Index::open(f.dir.path()/"index.sqlite",error);
    check(f.index!=nullptr,"index reopens independently of project schema");
    scan=f.scan();f.index->waitIdle();check(scan.queued==0&&f.index->stats().hashed==0,"restart uses persisted hashes");
}
void names() {
    Fixture f;
    const auto nfd=media::pathFromUtf8("cafe\xCC\x81.wav"),nfc=media::pathFromUtf8("caf\xC3\xA9.wav");
    write(f.root/nfd,"same");check(f.scan().ok,"NFD initial scan");f.finish();
    fs::rename(f.root/nfd,f.root/"temporary");fs::rename(f.root/"temporary",f.root/nfc);
    auto scan=f.scan();f.index->waitIdle();
    check(scan.ok&&scan.unchanged==1&&f.index->entries().size()==1&&f.index->stats().hashed==1,"NFD NFC rename is one unchanged file");
    check(!f.index->entries().empty() &&
              f.index->entries().front().relativePath == media::pathUtf8(nfc),
          "actual spelling retained for file IO");
    // Inject a probed-insensitive provider result independently of CI host OS.
    Fixture folded;folded.volume.caseSensitive=false;write(folded.root/"Kick","beat");folded.scan();folded.finish();
    fs::rename(folded.root/"Kick",folded.root/"temp");fs::rename(folded.root/"temp",folded.root/"KICK");
    scan=folded.scan();folded.index->waitIdle();check(scan.unchanged==1&&folded.index->stats().hashed==1,"case folded only when provider says insensitive");
    Fixture sensitive;
    if(sensitive.volume.caseSensitive) {
        write(sensitive.root/"a","lower");write(sensitive.root/"A","upper");sensitive.scan();sensitive.finish();
        check(sensitive.index->entries().size()==2,"case sensitive volume keeps different names");
    } else check(true,"case sensitive distinction skipped on insensitive test volume");
    Fixture collision;
    if(collision.volume.caseSensitive) {
        write(collision.root/nfd,"one");write(collision.root/nfc,"two");
        if(!fs::equivalent(collision.root/nfd,collision.root/nfc)) check(!collision.scan().ok&&collision.index->entries().empty(),"simultaneous canonical collision fails without mutation");
        else check(true,"filesystem already canonicalizes names");
    } else check(true,"filesystem already canonicalizes names");
    {
        Fixture distinct;
        distinct.volume.caseSensitive = false;
        write(distinct.root / media::pathFromUtf8("Stra\xC3\x9F" "e.wav"), "eszett");
        write(distinct.root / "Strasse.wav", "double-s");
        write(distinct.root / media::pathFromUtf8("\xC4\xB0.wav"), "dotted-i");
        write(distinct.root / "i.wav", "plain-i");
        write(distinct.root / media::pathFromUtf8("\xEF\xAC\x81" "le.wav"), "ligature");
        write(distinct.root / "file.wav", "ascii");
        const auto distinctScan = distinct.scan();
        // A volume may already alias a pair on write. Every distinct on-disk
        // file must still have a row, including both spellings wherever supported.
        const auto distinctPair = [&](const char *one, const char *two) -> std::size_t {
            return fs::equivalent(distinct.root / media::pathFromUtf8(one), distinct.root / media::pathFromUtf8(two)) ? 1 : 2;
        };
        const auto physical = distinctPair("Stra\xC3\x9F" "e.wav", "Strasse.wav") +
                              distinctPair("\xC4\xB0.wav", "i.wav") + distinctPair("\xEF\xAC\x81" "le.wav", "file.wav");
        if (!distinctScan.ok || distinctScan.files != physical || distinct.index->entries().size() != physical)
            std::printf("SC-1833: %zu physical, %llu scanned, %zu indexed, %s\n", physical,
                        static_cast<unsigned long long>(distinctScan.files), distinct.index->entries().size(),
                        distinctScan.error.c_str());
        check(distinctScan.ok && distinctScan.files == physical && distinct.index->entries().size() == physical,
              "case-insensitive scan keeps distinct German, Turkish and ligature filenames instead of aborting");
    }
    {
        Fixture accented;
        accented.volume.caseSensitive = false;
        const auto upperNfd = media::pathFromUtf8("CAFE\xCC\x81.wav");
        write(accented.root / upperNfd, "accent");
        check(accented.scan().ok, "case-insensitive NFD uppercase initial scan");
        accented.finish();
        fs::rename(accented.root / upperNfd, accented.root / "temp-accent");
        fs::rename(accented.root / "temp-accent", accented.root / nfc);
        const auto accentedScan = accented.scan();
        accented.index->waitIdle();
        check(accentedScan.ok && accentedScan.unchanged == 1 && accented.index->entries().size() == 1 &&
                  accented.index->stats().hashed == 1,
              "case-insensitive scan still matches uppercase NFD and lowercase NFC spellings");
    }
#if !defined(_WIN32) && !defined(__APPLE__)
    {
        Fixture invalidUtf8;
        write(invalidUtf8.root / "good.wav", "audio");
        write(invalidUtf8.root / fs::path("caf\xE9.txt"), "legacy");
        const auto utf8Scan = invalidUtf8.scan();
        const auto entries = invalidUtf8.index->entries();
        check(utf8Scan.ok && utf8Scan.files == 1 && entries.size() == 1 && entries.front().relativePath == "good.wav",
              "a single non-UTF-8 filename is skipped instead of aborting the folder scan");
        write(invalidUtf8.root / fs::path("bad\xE9.wav"), "legacy-wav");
        ui::LibraryPlace unindexed{"Legacy", invalidUtf8.root, "folder:legacy"};
        try {
            const auto listed = ui::readUnindexedPlace(unindexed, {});
            check(listed.size() == 1 && listed.front().name == "good.wav",
                  "readUnindexedPlace skips a non-UTF-8 audio filename instead of throwing");
        } catch (const std::exception &error) {
            check(false, error.what());
        }
    }
#endif
}
void annotations() {
    Fixture a,b;write(a.root/"left","same bytes");write(b.root/"right","same bytes");a.scan();b.scan();a.finish();b.finish();
    const auto annotationEntries = a.index->entries();
    const auto hash = annotationEntries.empty() ? std::string{} : annotationEntries.front().hash;
    std::string error;
    const Json data={{"version",1},{"media",{{hash,{{"tags",{"warm"}},{"bpm",120},{"rating",4}}}}}};
    check(a.index->importJson(data.dump(),error),"metadata accepts content hash key");
    check(b.index->importJson(a.index->exportJson(),error),"metadata imports across paths");
    check(!b.index->entries().empty() && Json::parse(b.index->exportJson())
                                             .at("media")
                                             .contains(b.index->entries().front().hash),
          "import matches by hash not path");
    Json more={{"version",1},{"media",{{hash,{{"tags",{"soft","warm"}},{"rating",5}}}}}};
    check(b.index->importJson(more.dump(),error),"metadata merges");
    auto merged=Json::parse(b.index->exportJson())["media"][hash];
    check(merged["tags"].size()==2&&merged["bpm"]==120&&merged["rating"]==5,"merge unions tags preserves missing fields overwrites supplied scalar");
    const auto before=b.index->exportJson();more["media"]["not-a-hash"]={{"rating",1}};
    check(!b.index->importJson(more.dump(),error)&&b.index->exportJson()==before,"bad later key rolls back whole import");
    Json byPath={{"version",1},{"media",{{"right",{{"rating",1}}}}}};
    check(!b.index->importJson(byPath.dump(),error),"path keyed import refused");
    more=data;more["media"][hash]["rating"]=6;check(!b.index->importJson(more.dump(),error),"invalid rating refused");
    more=data;more["media"][hash]["bpm"]=0;check(!b.index->importJson(more.dump(),error),"invalid BPM refused");
    Fixture later;check(later.index->importJson(data.dump(),error),"hash metadata may arrive before its file");
    check(b.index->editTag(b.volume.id, "right", "Bass", true, error) &&
          b.index->editTag(b.volume.id, "right", "warm", false, error), "SC-140: add and remove authored tags");
    const auto changed = Json::parse(b.index->exportJson()).at("media").at(hash);
    check(changed.at("tags") == Json::array({"Bass", "soft"}) && changed.at("rating") == 5 && changed.at("bpm") == 120,
          "SC-140: tag edits preserve tempo, rating and other tags");
    fs::rename(b.root / "right", b.root / "moved");
    b.scan();
    b.finish();
    const auto files = b.index->entries();
    check(std::ranges::any_of(files, [](const auto &entry) {
        return entry.relativePath == "moved" && entry.tags == std::vector<std::string>{"Bass", "soft"};
    }), "SC-140: the tags follow the content after a rename");
}
void cancellation() {
    {
        Fixture idle(true);
        for (unsigned n=0;n<20;++n) {
            idle.index->waitIdle();
            idle.index->cancel(); idle.index->start();
        }
        idle.index->cancel();
        check(idle.index->stats().hashed==0,"idle worker cancellation and restart complete");
    }
    std::promise<void> entered;
    auto started = entered.get_future();
    Fixture f(true, [&](const fs::path& path, std::stop_token stop) {
        std::promise<void> cancelled;
        auto stopped = cancelled.get_future();
        std::stop_callback wake(stop, [&] { cancelled.set_value(); });
        entered.set_value();
        stopped.wait();
        return media::blake3File(path, stop);
    });
    write(f.root/"big",std::string(1024,'x'));check(f.scan().ok,"cancellation setup");
    if (started.wait_for(std::chrono::seconds(90)) != std::future_status::ready)
        throw std::runtime_error("timed out waiting for the library worker to enter the hash callback");
    check(!f.index->entries().empty() && f.index->entries().front().hash.empty(),
          "browse remains available while hash runs");
    f.index->cancel();
    check(!f.index->entries().empty() && f.index->entries().front().hash.empty() &&
              f.index->stats().hashed == 0,
          "cancel leaves resumable pending row");
    std::string error;f.index.reset();f.index=library::Index::open(f.dir.path()/"index.sqlite",error);f.index->waitIdle();
    check(f.index->stats().hashed==1,"reopen resumes pending hashes");
    std::stop_source stop;stop.request_stop();check(media::blake3File(f.root/"big",stop.get_token()).error==media::HashError::cancelled,"chunk hasher honors stop token");
    Fixture changed(true,[](const fs::path& path,std::stop_token token){auto hash=media::blake3File(path,token);write(path,"changed size after read");return hash;});
    write(changed.root/"file","x");changed.scan();changed.index->waitIdle();
    check(!changed.index->entries().empty() && changed.index->entries().front().hash.empty() &&
              !changed.index->entries().front().error.empty(),
          "concurrent modification never publishes stale hash");
}
void foreignDatabases() {
    test::TempDirectory temp{"library","headers"};std::string error;
    auto file=temp.path()/"foreign.sqlite";
    {SQLite::Database db(media::pathUtf8(file),SQLite::OPEN_READWRITE|SQLite::OPEN_CREATE);db.exec("CREATE TABLE precious(value TEXT); INSERT INTO precious VALUES('keep');");}
    check(!library::Index::open(file,error),"populated id-zero database refused");
    {SQLite::Database db(media::pathUtf8(file));check(db.execAndGet("SELECT value FROM precious").getString()=="keep","foreign database untouched");}
    auto newer=temp.path()/"newer.sqlite";
    {SQLite::Database db(media::pathUtf8(newer),SQLite::OPEN_READWRITE|SQLite::OPEN_CREATE);db.exec("PRAGMA application_id=1094994252;PRAGMA user_version=2;");}
    check(!library::Index::open(newer,error),"future version refused");
    StoreError storeError;auto project=Store::createEmpty(temp.path()/"song.adi",storeError);project->close();project.reset();
    check(!library::Index::open(temp.path()/"song.adi",error),"adi project refused as library");
    check(!library::Index::open({},error),"empty caller path refused");
}
bool sameEntries(const std::vector<library::Entry> &a, const std::vector<library::Entry> &b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](const auto &left, const auto &right) {
                          return std::tie(left.volumeId, left.relativePath, left.hash, left.error,
                                          left.size, left.modifiedNs, left.present) ==
                                 std::tie(right.volumeId, right.relativePath, right.hash,
                                          right.error, right.size, right.modifiedNs, right.present);
                      });
}
void scanCancellationAndProgress() {
    Fixture f;
    std::stop_source already;
    already.request_stop();
    unsigned notifications = 0;
    library::Volume absent;
    absent.root = f.root / "not-there";
    const auto precancelled =
        f.index->scan(absent, {}, already.get_token(), [&](const auto &) { ++notifications; });
    check(!precancelled.ok && precancelled.cancelled && precancelled.files == 0 &&
              precancelled.queued == 0 && !precancelled.error.empty(),
          "pre-cancelled scan refuses before volume validation or filesystem access");
    check(notifications == 0 && f.index->entries().empty(),
          "pre-cancelled scan emits no progress and creates no index rows");
    fs::create_directory(f.root / "inside");
    fs::create_directory(f.root / "outside");
    write(f.root / "inside/a", "alpha");
    write(f.root / "inside/b", "beta");
    write(f.root / "outside/c", "untouched");
    check(f.scan().ok, "seed a complete library before cancellation");
    f.finish();
    f.index->cancel();
    const auto before = f.index->entries();
    const auto hashed = f.index->stats().hashed;
    check(before.size() == 3 && hashed == 3, "baseline scan has three hashed entries");
    fs::remove(f.root / "inside/a");
    write(f.root / "inside/b", "changed beta bytes");
    for (unsigned i = 0; i < 64; ++i)
        write(f.root / "inside" / ("new-" + std::to_string(i)), "new bytes " + std::to_string(i));
    std::stop_source during;
    std::vector<library::ScanProgress> progress;
    bool unchangedDuringCallbacks = true;
    const auto interrupted =
        f.index->scan(f.volume, "inside", during.get_token(), [&](const auto &state) {
            progress.push_back(state);
            unchangedDuringCallbacks =
                unchangedDuringCallbacks && sameEntries(before, f.index->entries());
            if (state.phase == library::ScanProgress::Phase::Discovering && state.files == 2)
                during.request_stop();
        });
    check(!interrupted.ok && interrupted.cancelled && interrupted.files == 0 &&
              interrupted.unchanged == 0 && interrupted.queued == 0,
          "cancelling inside one folder reports no committed rows or hash jobs");
    check(!progress.empty() && progress.back().phase == library::ScanProgress::Phase::Discovering &&
              progress.back().files == 2,
          "discovery observes cancellation before reading another entry");
    check(unchangedDuringCallbacks && sameEntries(before, f.index->entries()),
          "progress can inspect the index without deadlock and cancelled discovery preserves all "
          "prior rows");
    f.finish();
    check(f.index->stats().hashed == hashed,
          "cancelled metadata scan queues no replacement or new hashes");
    f.index->cancel();
    progress.clear();
    bool monotonic = true;
    std::uint64_t seen = 0, files = 0;
    const auto complete = f.index->scan(f.volume, "inside", {}, [&](const auto &state) {
        monotonic = monotonic && state.visited >= seen && state.files >= files;
        seen = state.visited;
        files = state.files;
        progress.push_back(state);
        unchangedDuringCallbacks =
            unchangedDuringCallbacks && sameEntries(before, f.index->entries());
    });
    check(complete.ok && !complete.cancelled && complete.files == 65 && complete.queued == 65,
          "a later scoped scan publishes every file from the same folder");
    check(
        monotonic && !progress.empty() &&
            progress.front().phase == library::ScanProgress::Phase::Discovering &&
            progress.back().phase == library::ScanProgress::Phase::Publishing &&
            progress.back().files == 65,
        "progress advances through discovery and announces publication outside the database lock");
    check(unchangedDuringCallbacks,
          "no progress callback runs after the publication transaction begins");
    const auto after = f.index->entries();
    const auto a = std::find_if(after.begin(), after.end(),
                                [](const auto &entry) { return entry.relativePath == "inside/a"; });
    const auto c = std::find_if(after.begin(), after.end(), [](const auto &entry) {
        return entry.relativePath == "outside/c";
    });
    check(after.size() == 67 && a != after.end() && !a->present && c != after.end() && c->present &&
              !c->hash.empty(),
          "completed scoped scan marks the missing file and preserves the other folder");
    f.finish();
    check(f.index->stats().hashed == hashed + 65, "only the completed scan adds new hash work");
    f.index->cancel();
    const auto saved = f.index->entries();
    fs::remove(f.root / "inside/b");
    write(f.root / "inside/late", "late file");
    std::stop_source publish;
    const auto stoppedBeforePublish =
        f.index->scan(f.volume, "inside", publish.get_token(), [&](const auto &state) {
            if (state.phase == library::ScanProgress::Phase::Publishing)
                publish.request_stop();
        });
    check(!stoppedBeforePublish.ok && stoppedBeforePublish.cancelled &&
              stoppedBeforePublish.queued == 0 && sameEntries(saved, f.index->entries()),
          "a stop from the publication notification cannot mark a missing file or publish staged "
          "rows");
    const auto observerError = f.index->scan(
        f.volume, "inside", {}, [](const auto &) { throw std::runtime_error("observer refused"); });
    check(!observerError.ok && !observerError.cancelled &&
              observerError.error.find("observer refused") != std::string::npos &&
              sameEntries(saved, f.index->entries()),
          "observer exception is a named failure before database publication");
    const auto unknown = f.index->scan(f.volume, "inside", {}, [](const auto &) { throw 7; });
    check(!unknown.ok && !unknown.cancelled &&
              unknown.error.find("progress observer") != std::string::npos &&
              sameEntries(saved, f.index->entries()),
          "nonstandard observer exception cannot escape or mutate the index");
    check(f.index->scan(f.volume, "inside").ok,
          "existing two-argument scan remains available after cancellations and observer errors");
}
void vanishedDuringDiscovery() {
    Fixture f;
    fs::create_directory(f.root / "churn");
    const std::vector<std::string> names{"a", "b", "c"};
    for (const auto &name : names) write(f.root / "churn" / name, name);
    bool removed = false;
    // After the first file is staged, delete all three. Entries the iterator
    // already enumerated now fail their stat with "not found".
    const auto scan = f.index->scan(f.volume, "churn", {}, [&](const auto &state) {
        if (!removed && state.phase == library::ScanProgress::Phase::Discovering && state.files == 1) {
            removed = true;
            for (const auto &name : names) fs::remove(f.root / "churn" / name);
        }
    });
    check(removed && scan.ok && !scan.cancelled && scan.files == 1 && scan.queued == 1 &&
              f.index->entries().size() == 1,
          "files deleted between enumeration and stat are skipped instead of failing the scan");
}
void failedPublicationReportsNoCounts() {
    Fixture f;
    write(f.root / "a", "alpha");
    write(f.root / "z", "zulu");
    check(f.scan().ok, "seed two files before a failed publication");
    const auto before = f.index->entries();
    fs::remove(f.root / "z");
    write(f.root / "b", "beta");
    {
        SQLite::Database side(media::pathUtf8(f.dir.path() / "index.sqlite"), SQLite::OPEN_READWRITE);
        side.exec("CREATE TRIGGER fail_missing BEFORE UPDATE OF present ON files WHEN NEW.present=0 "
                  "BEGIN SELECT RAISE(ABORT,'injected publication failure'); END;");
    }
    const auto failed = f.scan();
    check(!failed.ok && !failed.cancelled &&
              failed.error.find("injected publication failure") != std::string::npos,
          "a database fault during publication fails the scan");
    check(failed.files == 0 && failed.unchanged == 0 && failed.queued == 0 &&
              sameEntries(before, f.index->entries()),
          "a rolled-back publication reports no committed rows or hash jobs");
}
void vanishedDirectoryKeepsSiblings() {
    Fixture f;
    fs::remove(f.root / ".adi-volume-id");
    fs::create_directory(f.root / "removed");
    write(f.root / "removed" / "old", "old");
    write(f.root / "kept", "kept");
    bool removed = false;
    const auto scan = f.index->scan(f.volume, {}, {}, [&](const auto& state) {
        if (!removed && state.phase == library::ScanProgress::Phase::Discovering &&
            state.visited > state.files) {
            fs::remove_all(f.root / "removed");
            removed = true;
        }
    });
    const auto entries = f.index->entries();
    check(removed && scan.ok && scan.files == 1 && entries.size() == 1 &&
              entries.front().relativePath == "kept",
          "a directory removed before descent does not discard the surviving scan entries");
}
class RefuseDirectoryRead {
public:
    explicit RefuseDirectoryRead(fs::path folder) : folder_(std::move(folder)) {
#if defined(_WIN32)
        if (GetNamedSecurityInfoW(folder_.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                  &previous_, nullptr, &descriptor_) != ERROR_SUCCESS)
            return;
        EXPLICIT_ACCESSW deny{};
        wchar_t user[] = L"CURRENT_USER";
        BuildExplicitAccessWithNameW(&deny, user, FILE_LIST_DIRECTORY, DENY_ACCESS, NO_INHERITANCE);
        PACL updated = nullptr;
        if (SetEntriesInAclW(1, &deny, previous_, &updated) != ERROR_SUCCESS)
            return;
        applied_ = SetNamedSecurityInfoW(const_cast<wchar_t*>(folder_.c_str()), SE_FILE_OBJECT,
                                         DACL_SECURITY_INFORMATION, nullptr, nullptr, updated, nullptr) == ERROR_SUCCESS;
        LocalFree(updated);
#else
        if (::geteuid() == 0)
            return;
        std::error_code ec;
        fs::permissions(folder_, fs::perms::none, fs::perm_options::replace, ec);
        applied_ = !ec;
#endif
    }
    ~RefuseDirectoryRead() {
#if defined(_WIN32)
        if (applied_)
            (void)SetNamedSecurityInfoW(const_cast<wchar_t*>(folder_.c_str()), SE_FILE_OBJECT,
                                        DACL_SECURITY_INFORMATION, nullptr, nullptr, previous_, nullptr);
        if (descriptor_)
            LocalFree(descriptor_);
#else
        std::error_code ignored;
        if (applied_)
            fs::permissions(folder_, fs::perms::owner_all, fs::perm_options::replace, ignored);
#endif
    }
    RefuseDirectoryRead(const RefuseDirectoryRead&) = delete;
    RefuseDirectoryRead& operator=(const RefuseDirectoryRead&) = delete;
    bool refuses() const {
        if (!applied_)
            return false;
        std::error_code ec;
        fs::directory_iterator probe(folder_, ec);
        (void)probe;
        return ec == std::errc::permission_denied;
    }
private:
    fs::path folder_;
    bool applied_ = false;
#if defined(_WIN32)
    PACL previous_ = nullptr;
    PSECURITY_DESCRIPTOR descriptor_ = nullptr;
#endif
};
void unreadableSubfolderKeepsSiblings() {
    check(library::detail::isScanAccessDenied(std::make_error_code(std::errc::permission_denied)) &&
              library::detail::isScanAccessDenied(std::make_error_code(std::errc::operation_not_permitted)) &&
              !library::detail::isScanAccessDenied(std::make_error_code(std::errc::no_such_file_or_directory)) &&
              !library::detail::isScanAccessDenied(std::make_error_code(std::errc::io_error)),
          "unreadable subfolder check covers both permission_denied and macOS TCC operation_not_permitted");
    Fixture f;
    const auto blocked = f.root / "restricted";
    fs::create_directory(blocked);
    write(blocked / "secret.wav", "hidden");
    write(f.root / "kept.wav", "kept");
    {
        RefuseDirectoryRead lock(blocked);
        if (!lock.refuses()) {
            std::printf("SKIP: directory read denial unavailable on this user/filesystem\n");
            return;
        }
        const auto scan = f.scan();
        const auto entries = f.index->entries();
        check(scan.ok && scan.files == 1 && entries.size() == 1 && entries.front().relativePath == "kept.wav",
              "an unreadable subfolder does not abort an indexed Place scan or hide sibling samples");
        ui::LibraryPlace place{"Read-only", f.root, "folder:test"};
        std::vector<ui::LibraryFile> unindexed;
        bool threw = false;
        try { unindexed = ui::readUnindexedPlace(place, {}); }
        catch (const std::exception&) { threw = true; }
        check(!threw && unindexed.size() == 1 && unindexed.front().name == "kept.wav",
              "an unreadable subfolder does not abort an unindexed Place walk or hide sibling samples");
        // The unreadable folder itself as a Place root must still report failure.
        ui::LibraryPlace blockedRoot{"Blocked", blocked, "folder:blocked"};
        bool rootThrew = false;
        try { (void)ui::readUnindexedPlace(blockedRoot, {}); }
        catch (const fs::filesystem_error&) { rootThrew = true; }
        check(rootThrew, "an unreadable Place root itself still reports an error");
        check(!f.index->scan(f.volume, "restricted").ok, "an unreadable indexed scan root still reports an error");
    }
    const auto restored = f.scan();
    check(restored.ok && restored.files == 2 && f.index->entries().size() == 2,
          "the next scan includes the subfolder when access returns");
}
void failedCommitReleasesStagedHashes() {
    Fixture f;
    write(f.root / "kept", "kept");
    check(f.scan().ok, "seed an existing queued library hash");
    SQLite::Database side(media::pathUtf8(f.dir.path() / "index.sqlite"), SQLite::OPEN_READWRITE);
    side.exec("CREATE TABLE gate_parent(id INTEGER PRIMARY KEY);"
              "CREATE TABLE gate_child(id INTEGER REFERENCES gate_parent(id) DEFERRABLE INITIALLY DEFERRED);"
              "CREATE TRIGGER fail_commit AFTER INSERT ON files WHEN NEW.rel_path='fresh'"
              " BEGIN INSERT INTO gate_child VALUES(7); END;");
    write(f.root / "fresh", "fresh");
    const auto failed = f.scan();
    check(!failed.ok && failed.files == 0 && failed.queued == 0 && f.index->entries().size() == 1,
          "a deferred COMMIT refusal leaves the previous library rows intact");
    f.finish();
    check(f.index->stats().hashed == 1, "the older queued hash remains available after refusal");
    side.exec("DROP TRIGGER fail_commit");
    const auto retry = f.scan();
    f.index->waitIdle();
    check(retry.ok && retry.queued == 1 && f.index->stats().hashed == 2,
          "retry admits and hashes the new file after COMMIT refusal");
}
void vanishedRootFailsWithoutMarkingMissing() {
    Fixture f;
    const auto sub = f.root / "removable";
    fs::create_directory(sub);
    write(sub / "a.wav", "alpha");
    write(sub / "b.wav", "beta");
    write(sub / "c.wav", "gamma");
    check(f.scan().ok && f.index->entries().size() == 3, "seed three files inside a removable scan root");
    const auto before = f.index->entries();
    bool removed = false;
    bool deferredRemoval = false;
    const auto scan = f.index->scan(f.volume, "removable", {}, [&](const auto &state) {
        if (!removed && state.phase == library::ScanProgress::Phase::Discovering && state.files == 1) {
            std::error_code ec;
            fs::remove_all(sub, ec);
            if (!ec) {
                removed = true;
            } else {
                deferredRemoval = true;
                for (const auto *name : {"a.wav", "b.wav", "c.wav"})
                    fs::remove(sub / name, ec);
            }
        } else if (deferredRemoval && !removed && state.phase == library::ScanProgress::Phase::Publishing) {
            std::error_code ec;
            fs::remove_all(sub, ec);
            removed = !ec;
        }
    });
    check(removed && !scan.ok && !scan.cancelled && scan.files == 0 && sameEntries(before, f.index->entries()),
          "a scan root that vanishes mid-scan fails instead of marking unvisited files missing");
}

} // namespace
int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        identityAndScan();
        names();
        annotations();
        cancellation();
        foreignDatabases();
        scanCancellationAndProgress();
        vanishedDuringDiscovery();
        vanishedDirectoryKeepsSiblings();
        unreadableSubfolderKeepsSiblings();
        failedPublicationReportsNoCounts();
        failedCommitReleasesStagedHashes();
        vanishedRootFailsWithoutMarkingMissing();
    } catch (const std::exception &e) {
        check(false, e.what());
    }
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
