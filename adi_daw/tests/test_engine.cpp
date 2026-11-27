// SPDX-License-Identifier: GPL-3.0-or-later
//
// The snapshot handoff and the engine-side project model. ADR-0010, ADR-0019.
//
// The concurrency test is the one that matters. Everything else here could pass
// while the handoff is broken, because a single-threaded test cannot observe a
// use-after-free that only happens when the reader and writer race — and that
// race is the entire reason this mechanism exists.

#include "temp_directory.hpp"

#include "adi/engine/process.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/ui/arrangement_geometry.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/history.hpp"
#include "adi/track_audio_output.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <utility>
#include <exception>
#include <filesystem>
#include <string>
#include <string_view>
#include <stdexcept>
#include <thread>

namespace {

namespace fs = std::filesystem;
using namespace adi;
using namespace adi::engine;

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& what) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("  FAIL  %s\n", what.c_str());
    }
}
void section(const char* s) { std::printf("[%s]\n", s); }

/// A snapshot with a self-check, so a reader can tell a live one from freed
/// memory. Reading freed memory usually still looks plausible, which is exactly
/// the failure this has to be able to see.
struct Probe : Sequenced {
    static constexpr std::uint64_t kMagic = 0xA51DA51DA51DA51Dull;
    std::uint64_t magic = kMagic;
    std::vector<int> payload;
    explicit Probe(std::size_t n = 64) : payload(n, 7) {}
    ~Probe() override { magic = 0xDEADDEADDEADDEADull; }   // poison on free
    [[nodiscard]] bool intact() const {
        if (magic != kMagic) return false;
        for (int v : payload)
            if (v != 7) return false;
        return true;
    }
};

struct Scratch {
    adi::test::TempDirectory temp; // destroyed after store/file members
    fs::path dir;
    std::unique_ptr<Store> store;
    explicit Scratch(const char* n)
        : temp("engine", n), dir(temp.path()) {
        StoreError e = StoreError::Ok;
        store = Store::createEmpty(dir / "p.adi", e);
    }
};

// --- the publisher, single threaded ------------------------------------------------

void testPublishAndRead() {
    section("publish / read / retire");
    SnapshotPublisher<Probe> p;

    {
        SnapshotPublisher<Probe>::AudioRead r(p);
        check(!r.valid(), "nothing published yet, so the reader sees nothing");
    }

    p.publish(std::make_unique<Probe>());
    check(p.publishedSeq() == 1, "first snapshot is seq 1");
    {
        SnapshotPublisher<Probe>::AudioRead r(p);
        check(r.valid() && r->intact(), "the reader sees a live snapshot");
        check(r->seq == 1, "with the sequence the publisher stamped");
    }
    check(p.inUseSeq() == 1, "and announced which one it is on");
    check(p.retainedCount() == 0, "nothing retired yet");

    p.publish(std::make_unique<Probe>());
    check(p.retainedCount() == 1, "the previous snapshot is retired, not freed");
    check(p.collect() == 0,
          "and NOT collected: the reader is still announcing seq 1, and the free "
          "condition is strictly greater");

    {
        SnapshotPublisher<Probe>::AudioRead r(p);
        check(r->seq == 2, "the reader picks up the new snapshot");
    }
    check(p.collect() == 1, "now the old one is freed");
    check(p.retainedCount() == 0, "and the retired list is empty");
}

void testStrictlyGreater() {
    section("the free condition is strictly greater, not >=");
    SnapshotPublisher<Probe> p;
    p.publish(std::make_unique<Probe>());

    // Reader takes snapshot 1 and stays on it, as it would for a whole block.
    SnapshotPublisher<Probe>::AudioRead held(p);
    check(held->seq == 1, "reader is on seq 1");

    p.publish(std::make_unique<Probe>());
    p.publish(std::make_unique<Probe>());
    check(p.retainedCount() == 2, "two snapshots retired");

    // inUse == 1. A >= condition would free seq 1 here, while `held` points at
    // it. This is the exact off-by-one the mechanism turns on.
    check(p.collect() == 0, "nothing is freed while the reader is inside seq 1");
    check(held->intact(), "and the snapshot the reader holds is still valid");
}

// --- the concurrency test ------------------------------------------------------------

void testConcurrentHandoff() {
    section("concurrent publish / read / collect");

    SnapshotPublisher<Probe> p;
    p.publish(std::make_unique<Probe>());

    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> blocks{0};
    std::atomic<std::uint64_t> corrupt{0};
    std::atomic<std::uint64_t> empty{0};

    // The "audio thread": tight blocks, each acquiring once and using the
    // snapshot throughout, exactly as a process callback would.
    std::thread audio([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            SnapshotPublisher<Probe>::AudioRead r(p);
            if (!r.valid()) {
                empty.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            // Touch the whole payload, as real work would, so a freed snapshot
            // has every chance to be observed rather than skated over.
            if (!r->intact()) corrupt.fetch_add(1, std::memory_order_relaxed);
            std::uint64_t sum = 0;
            for (int v : r->payload) sum += static_cast<std::uint64_t>(v);
            if (sum != r->payload.size() * 7) corrupt.fetch_add(1, std::memory_order_relaxed);
            blocks.fetch_add(1, std::memory_order_relaxed);
        }
    });

    // The message thread: publish hard, collect occasionally -- the realistic
    // pattern, since collection is on a timer and publication is on edits.
    std::uint64_t published = 0, freed = 0;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
    while (std::chrono::steady_clock::now() < until) {
        for (int i = 0; i < 64; ++i) {
            p.publish(std::make_unique<Probe>());
            ++published;
        }
        freed += p.collect();
    }
    stop.store(true, std::memory_order_relaxed);
    audio.join();

    // ONE MORE READ BEFORE THE FINAL COLLECT, and it is not a formality.
    //
    // `inUse_` only advances when a reader acquires. Once the audio thread
    // has stopped it is frozen at whatever sequence that thread last took,
    // and `collect()` frees strictly `inUse > seq` -- so every snapshot the
    // writer published after the reader's last acquire is unreclaimable.
    // Whether any exist is pure timing: it depends on which thread got the
    // last turn before `stop` was seen.
    //
    // That made the two assertions below FLAKY, which is how it presented --
    // "32 left" out of 943040 on a hardened-libc++ CI run, reproducible here
    // about once in thirty. The publisher is not leaking: its destructor
    // frees `retired_`, and in a running DAW the audio thread never stops, so
    // `inUse_` never freezes. The test was asserting a property that only
    // holds while somebody is still reading.
    //
    // So: read once more, exactly as a real audio thread would on its next
    // block, and then collect.
    { SnapshotPublisher<Probe>::AudioRead r(p); (void) r.valid(); }
    freed += p.collect();

    std::printf("        %llu blocks read, %llu published, %llu freed, %zu retained\n",
                static_cast<unsigned long long>(blocks.load()),
                static_cast<unsigned long long>(published),
                static_cast<unsigned long long>(freed), p.retainedCount());

    check(blocks.load() > 1000, "the reader actually ran, " +
                                    std::to_string(blocks.load()) + " blocks");
    check(published > 1000, "and the writer actually published, " +
                                std::to_string(published));
    check(corrupt.load() == 0,
          "the reader NEVER saw a freed or torn snapshot, saw " +
              std::to_string(corrupt.load()));
    check(empty.load() == 0, "and never saw a null snapshot after the first publish");

    // Everything but the live one must eventually be reclaimed, or the mechanism
    // leaks under exactly the load it is meant for.
    check(p.retainedCount() <= 1,
          "retired snapshots are reclaimed rather than accumulating, " +
              std::to_string(p.retainedCount()) + " left");
    check(freed >= published - 2,
          "nearly everything published was freed: " + std::to_string(freed) + " of " +
              std::to_string(published));
}

// --- structural sharing -----------------------------------------------------------------

void testTakeLaneSnapshot() {
    section("DF-E35 take lane snapshot admission");
    Scratch scratch("take-snapshot");
    if (!scratch.store) return;
    auto& store = *scratch.store;
    store.db().exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Comp',48000);"
        "INSERT INTO tracks(id,kind,name) VALUES(21,'audio','Vocal'),(22,'audio','Other');"
        "INSERT INTO lanes(id,track_id,kind) VALUES(301,21,'take'),(302,21,'take');"
        "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
        "(41,21,'audio','Main',11,80),(42,21,'audio','Take',11,80);");
    const auto before = SnapshotBuilder::fromStore(store);
    const auto* original = before->findTrack(21);
    adi::ui::ArrangementGeometry geometry;
    const auto* top = original ? geometry.hit(*original, 12) : nullptr;
    check(original && original->clips.size() == 2 && original->takeClips.empty() && top && top->id == 42,
          "normal overlapping clips retain the existing main-row hit precedence");
    if (!original || original->clips.size() != 2) return;

    OpRequest attach;
    attach.opType = "clip.setLane";
    attach.payload = {{"id", 42}, {"lane", 301}};
    check(OpJournal(store).commit(attach).ok, "existing operation attaches the clip to take 301");
    const auto first = SnapshotBuilder::fromStore(store, *before);
    const auto* track = first->findTrack(21);
    const auto* hit = track ? geometry.hit(*track, 12) : nullptr;
    check(track && track->clips.size() == 1 && hit && hit->id == 41,
          "main-row hit skips the overlapping take while retaining the main clip");
    if (!track || track->takeClips.size() != 1 || track->clips.size() != 1) {
        check(false, "take projection retains the attached clip on its named lane");
        return;
    }
    const auto take = track->takeClips.front();
    check(take->id == 42 && take->laneId == 301 && take != original->clips.back() &&
          track->clips.front() == original->clips.front() &&
          first->findTrack(22) == before->findTrack(22),
          "lane change replaces only the affected node and shares the main clip and other track");

    attach.payload["lane"] = 302;
    check(OpJournal(store).commit(attach).ok, "existing operation moves the take to sibling lane 302");
    const auto second = SnapshotBuilder::fromStore(store, *first);
    const auto* moved = second->findTrack(21);
    check(moved && moved->takeClips.size() == 1 && moved->takeClips.front()->laneId == 302 &&
          moved->takeClips.front() != take, "lane identity participates in sample-independent snapshot equality");
    const auto unchanged = SnapshotBuilder::fromStore(store, *second);
    check(unchanged->findTrack(21) == moved &&
          SnapshotBuilder::sharedNodeCount(*second, *unchanged) == 5,
          "unchanged rebuild shares both clip nodes, both tracks and tempo");
    check(History(store).undo().ok && History(store).undo().ok, "Undo restores the two original main placements");
    const auto restored = SnapshotBuilder::fromStore(store, *unchanged);
    const auto* restoredTrack = restored->findTrack(21);
    const auto* restoredHit = restoredTrack ? geometry.hit(*restoredTrack, 12) : nullptr;
    check(restoredTrack && restoredTrack->takeClips.empty() && restoredHit && restoredHit->id == 42,
          "the projected lane move reverses through history");
}

void testStructuralSharing() {
    section("ADR-0019 structural sharing");
    Scratch sc("sharing");
    if (!sc.store) return;
    auto& s = *sc.store;
    s.db().exec("INSERT INTO project(id,name,sample_rate) VALUES (1,'S',48000)");

    OpJournal j(s);
    for (int i = 1; i <= 20; ++i) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", i}, {"kind", "midi"}, {"name", "T" + std::to_string(i)}};
        j.commit(r);
    }

    const auto a = SnapshotBuilder::fromStore(s);
    check(a->tracks.size() == 20, "20 tracks in the snapshot");

    // Rebuilding with no change must share EVERYTHING -- otherwise a publish
    // triggered by something unrelated rebuilds the world.
    const auto b = SnapshotBuilder::fromStore(s, *a);
    check(SnapshotBuilder::sharedNodeCount(*a, *b) == 21,
          "an unchanged rebuild shares all 20 tracks and the tempo map, saw " +
              std::to_string(SnapshotBuilder::sharedNodeCount(*a, *b)));

    // Move ONE fader. 19 tracks must still be shared by pointer.
    OpRequest vol;
    vol.opType = "mixer.setVolume";
    vol.payload = {{"id", 7}, {"db", -6.0}};
    check(j.commit(vol).ok, "moved one fader");

    const auto c = SnapshotBuilder::fromStore(s, *b);
    const auto shared = SnapshotBuilder::sharedNodeCount(*b, *c);
    check(shared == 20,
          "one fader move rebuilds one track and shares the other 19 plus the "
          "tempo map, saw " + std::to_string(shared));
    check(c->findTrack(7)->volumeDb == -6.0f, "and the changed track has the new value");
    check(b->findTrack(7)->volumeDb == 0.0f,
          "while the PREVIOUS snapshot is untouched -- it is immutable, and the "
          "audio thread may still be reading it");
}

void testWindowMetadata() {
    section("N6: hierarchy, names, colors and meter edits reach immutable snapshots");
    Scratch sc("window-metadata");
    if (!sc.store) throw std::runtime_error("create metadata fixture");
    auto& s = *sc.store;
    s.db().exec("INSERT INTO project(id,name) VALUES(1,'Window');"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                "(1,'group','Outer',10),(2,'group','Inner',3),(3,'midi','Child',7),(4,'master','Master',20);"
                "UPDATE tracks SET parent_id=1 WHERE id=2;"
                "UPDATE tracks SET parent_id=2 WHERE id=3;");
    OpJournal journal(s);
    for (int id : {10,11}) {
        OpRequest q;
        q.opType = "clip.create";
        q.payload = {{"id",id},{"track",3},{"kind","midi"},{"pos",0},{"length",5765760}};
        if (!journal.commit(q).ok) throw std::runtime_error("create metadata clip");
    }
    s.db().exec("UPDATE clips SET name='Phrase' WHERE id=10");
    auto before = SnapshotBuilder::fromStore(s);
    check(before->findTrack(1)->parent == 0 && before->findTrack(4)->parent == 0 &&
          before->findTrack(2)->parent == 1 && before->findTrack(3)->parent == 2,
          "top-level zero and both nested parents are projected");
    check(before->findTrack(3)->indexInParent == 7 && before->findTrack(2)->kind == "group" &&
          before->findTrack(4)->kind == "master", "sibling places and track kinds are projected");
    check(!before->findTrack(3)->color && before->findTrack(3)->clips[0]->name == "Phrase",
          "absent color remains absent and the clip keeps its name");
    check(before->meters.size() == 1 && before->meters[0].start_ticks == 0 &&
          before->meters[0].numerator == 4 && before->meters[0].denominator == 4,
          "an empty signature map has the implicit 4/4 at zero");

    auto editTrack = [&](const char* sql, auto value, const std::string& label) {
        s.db().exec(sql);
        auto after = SnapshotBuilder::fromStore(s, *before);
        check(value(*after->findTrack(3)) && !value(*before->findTrack(3)), label + " changes only in the new snapshot");
        check(after->findTrack(3) != before->findTrack(3) &&
              after->findTrack(3)->clips == before->findTrack(3)->clips &&
              after->findTrack(1) == before->findTrack(1) && after->findTrack(2) == before->findTrack(2) &&
              after->findTrack(4) == before->findTrack(4) && after->tempo == before->tempo,
              label + " replaces its track, sharing its clips and unrelated nodes");
        auto unchanged = SnapshotBuilder::fromStore(s, *after);
        check(unchanged->findTrack(3) == after->findTrack(3), label + " shares again when unchanged");
        before = std::move(after);
    };
    editTrack("UPDATE tracks SET parent_id=1 WHERE id=3", [](const TrackNode& t) {return t.parent==1;}, "parent");
    editTrack("UPDATE tracks SET index_in_parent=1 WHERE id=3", [](const TrackNode& t) {return t.indexInParent==1;}, "place");
    editTrack("UPDATE tracks SET kind='audio' WHERE id=3", [](const TrackNode& t) {return t.kind=="audio";}, "kind");
    editTrack("UPDATE tracks SET color=0 WHERE id=3", [](const TrackNode& t) {return t.color==0;}, "explicit zero color");
    editTrack("UPDATE tracks SET color=2309737967 WHERE id=3", [](const TrackNode& t) {return t.color==2309737967LL;}, "wide color");
    editTrack("UPDATE tracks SET color=NULL WHERE id=3", [](const TrackNode& t) {return !t.color;}, "cleared color");
    editTrack("UPDATE tracks SET parent_id=NULL WHERE id=3", [](const TrackNode& t) {return t.parent==0;}, "top-level parent");
    editTrack("UPDATE tracks SET frozen=1 WHERE id=3", [](const TrackNode& t){return t.frozen;}, "frozen switch");
    s.db().exec("INSERT INTO media_files(id,hash_blake3) VALUES(88,'freeze-cache')");
    editTrack("UPDATE tracks SET freeze_media_id=88 WHERE id=3", [](const TrackNode& t){return t.freezeMediaId==88;}, "cache media identity");
    editTrack("INSERT INTO frozen_renders VALUES(3,88,88,100,48000,2,'fp',x'00',0)", [](const TrackNode& t){return t.freezeMode=="wet";}, "stored wet cache mode");

    s.db().exec("UPDATE clips SET name='Renamed' WHERE id=10");
    auto renamed = SnapshotBuilder::fromStore(s, *before);
    const auto& oldClips = before->findTrack(3)->clips;
    const auto& newClips = renamed->findTrack(3)->clips;
    check(newClips[0]->name=="Renamed" && oldClips[0]->name=="Phrase" && newClips[0]!=oldClips[0],
          "renaming a clip replaces its node and preserves the previous name");
    check(renamed->findTrack(3)!=before->findTrack(3) && newClips[1]==oldClips[1] &&
          renamed->findTrack(1)==before->findTrack(1) && renamed->tempo==before->tempo,
          "a clip rename rebuilds only its path to the root");
    auto unchanged = SnapshotBuilder::fromStore(s, *renamed);
    check(unchanged->findTrack(3)==renamed->findTrack(3), "unchanged clip names retain sharing");
    before = std::move(renamed);

    auto editMeters = [&](const char* sql, auto value, const std::string& label) {
        s.db().exec(sql);
        auto after = SnapshotBuilder::fromStore(s, *before);
        check(value(after->meters) && !value(before->meters), label + " is visible only in the new root");
        check(after->tracks==before->tracks && after->tempo==before->tempo,
              label + " shares all track, clip and tempo nodes");
        before = std::move(after);
    };
    editMeters("INSERT INTO time_signature_map VALUES(1,46126080,3,4)",
               [](const auto& m) {return m.size()==2 && m[1].start_ticks==46126080;}, "late first signature");
    check(textproj::renderPosition(46126080,before->meters)=="3|1|0",
          "implicit 4/4 before a late first signature preserves bar numbering");
    editMeters("INSERT INTO time_signature_map VALUES(2,57657600,5,8)",
               [](const auto& m) {return m.size()==3 && m[2].numerator==5;}, "signature insertion");
    editMeters("UPDATE time_signature_map SET pos_ticks=69189120 WHERE id=1",
               [](const auto& m) {return m[1].numerator==5 && m[2].start_ticks==69189120;}, "signature position and sorting");
    editMeters("UPDATE time_signature_map SET numerator=255 WHERE id=1",
               [](const auto& m) {return m.back().numerator==255;}, "signature numerator");
    editMeters("UPDATE time_signature_map SET denominator=128 WHERE id=1",
               [](const auto& m) {return m.back().denominator==128;}, "signature denominator");
    editMeters("INSERT INTO time_signature_map VALUES(3,0,7,8)",
               [](const auto& m) {return m.size()==3 && m.front().numerator==7 && m.front().denominator==8;}, "explicit signature at zero");
    editMeters("DELETE FROM time_signature_map WHERE id=1",
               [](const auto& m) {return m.size()==2 && m.back().numerator==5;}, "signature deletion");
}

// --- tempo ----------------------------------------------------------------------------

void testRecordingSnapshot() {
    section("N64: record controls are published as track values");
    Scratch project("recording-snapshot");
    if (!project.store) throw std::runtime_error("create recording snapshot fixture");
    auto& store=*project.store;
    store.db().exec("INSERT INTO tracks(id,kind) VALUES(1,'audio'),(2,'midi')");
    const auto initial=SnapshotBuilder::fromStore(store);
    const auto* original=initial->findTrack(1);
    if (!original) throw std::runtime_error("read source track");
    check(!original->recordArmed && original->monitorMode==0 && !original->inputRef,
          "record controls preserve the stored Off and SQL NULL defaults");
    const auto change=[&](const Snapshot& previous,const char* operation,Payload payload) {
        OpRequest request;
        request.opType=operation;
        request.payload=std::move(payload);
        const auto result=OpJournal(store).commit(request);
        if (!result.ok) throw std::runtime_error(result.error);
        return SnapshotBuilder::fromStore(store,previous);
    };
    const auto armed=change(*initial,"track.setArm",{{"id",1},{"armed",true}});
    const auto monitored=change(*armed,"track.setMonitorMode",{{"id",1},{"mode",1}});
    const auto empty=change(*monitored,"track.setInput",{{"id",1},{"input",""}});
    check(armed->findTrack(1)!=original && armed->findTrack(1)->recordArmed &&
          !original->recordArmed,"an Arm edit replaces only the current track node");
    check(monitored->findTrack(1)!=armed->findTrack(1) &&
          monitored->findTrack(1)->monitorMode==1 && armed->findTrack(1)->monitorMode==0,
          "monitor mode participates in immutable track sharing");
    check(empty->findTrack(1)!=monitored->findTrack(1) && empty->findTrack(1)->inputRef=="" &&
          !monitored->findTrack(1)->inputRef,"input reference distinguishes empty text from SQL NULL");
    check(initial->findTrack(2)==empty->findTrack(2) &&
          SnapshotBuilder::fromStore(store,*empty)->findTrack(1)==empty->findTrack(1),
          "unchanged record controls reuse their track node");

    const auto bound=change(*empty,"track.setInput",{{"id",1},{"input","audio:external:2"}});
    check(bound->findTrack(1)->inputRef=="audio:external:2",
          "the snapshot exposes the saved input reference");
    check(History(store).undo().ok && SnapshotBuilder::fromStore(store,*bound)->findTrack(1)->inputRef=="",
          "undo republishes the previous input reference");
}

void testTrackDelaySnapshot() {
    Scratch scratch("track_delay_snapshot");auto& store=*scratch.store;
    store.db().exec("INSERT INTO project(id,sample_rate) VALUES(1,96000);"
        "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Delayed'),(2,'audio','No strip');"
        "INSERT INTO mixer_strip(track_id,delay_samples) VALUES(1,960)");
    auto first=SnapshotBuilder::fromStore(store);
    check(first->findTrack(1)->delaySamples==960,"snapshot carries positive stored track delay");
    check(first->findTrack(2)->delaySamples==0,"missing strip defaults to zero delay");
    check(first->sampleRate==96000 && 1000.0*static_cast<double>(first->findTrack(1)->delaySamples)/first->sampleRate==10,
          "delay units use the project's rate, so 960 at 96 kHz is 10 ms");
    OpRequest delay;delay.opType="mixer.setDelay";delay.payload={{"id",1},{"samples",-480}};
    check(OpJournal(store).commit(delay).ok,"existing track-delay op commits");
    auto changed=SnapshotBuilder::fromStore(store,*first);
    check(changed->findTrack(1)->delaySamples==-480,"snapshot preserves a negative delay");
    check(changed->tracks[0]!=first->tracks[0] && changed->tracks[1]==first->tracks[1],"delay-only edit replaces its track and shares its sibling");
    auto sameDelay=SnapshotBuilder::fromStore(store,*changed);
    check(sameDelay->tracks==changed->tracks,"unchanged delay retains structural sharing");
    check(History(store).undo().ok && SnapshotBuilder::fromStore(store,*sameDelay)->findTrack(1)->delaySamples==960,
          "undo publishes the prior delay value");
    store.db().exec("DELETE FROM mixer_strip WHERE track_id=1");
    auto removed=SnapshotBuilder::fromStore(store,*changed);
    check(removed->findTrack(1)->delaySamples==0 && removed->tracks[0]!=changed->tracks[0],"removing the strip resets delay and replaces its node");
}

void testTrackAudioOutputEdit() {
    section("SC-277 explicit audio destinations");
    Scratch scratch("track-audio-output");
    if (!scratch.store)
        return;
    auto &store = *scratch.store;
    auto &db = store.db();
    db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Routing',48000);"
            "INSERT INTO tracks(id,kind,name,parent_id) VALUES"
            "(1,'master','Main',NULL),(21,'audio','Source',NULL),(22,'audio','Receiver',NULL),"
            "(24,'group','Group',NULL),(25,'return','Room',24);"
            "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind) VALUES(500,'track',22,'track',21,'send');");
    const std::array<std::int64_t, 1> source{21};
    const auto conflict = prepareTrackAudioOutput(store, source, 22);
    check(!conflict.ok && conflict.requests.empty() && db.execAndGet("SELECT COUNT(*) FROM routing").getInt() == 1,
          "a track destination cannot silently displace the return-path send");
    db.exec("DELETE FROM routing WHERE id=500");
    const auto toReceiver = prepareTrackAudioOutput(store, source, 22);
    check(toReceiver.ok && toReceiver.requests.size() == 1 && OpJournal(store).commit(toReceiver.requests).ok &&
              db.execAndGet("SELECT dst_id FROM routing WHERE src_id=21").getInt64() == 22,
          "the track can send its main output directly to a receiving audio track");
    const std::array<std::int64_t, 1> receiver{22};
    check(!prepareTrackAudioOutput(store, receiver, 21).ok,
          "direct and transitive main feedback is refused");
    const auto toGroup = prepareTrackAudioOutput(store, source, 24);
    check(toGroup.ok && toGroup.requests.size() == 2 && OpJournal(store).commit(toGroup.requests).ok &&
              db.execAndGet("SELECT dst_id FROM routing WHERE src_id=21").getInt64() == 24,
          "a replacement writes exactly one main output");
    check(History(store).undo().ok && db.execAndGet("SELECT dst_id FROM routing WHERE src_id=21").getInt64() == 22,
          "one undo restores the prior explicit destination");
    const auto toMain = prepareTrackAudioOutput(store, source, 1);
    check(toMain.ok && toMain.requests.size() == 1 && toMain.requests.front().opType == "routing.disconnect" &&
              OpJournal(store).commit(toMain.requests).ok &&
              db.execAndGet("SELECT COUNT(*) FROM routing WHERE src_id=21 AND kind='main'").getInt() == 0,
          "returning to the implicit destination removes the override");
    const std::array<std::int64_t, 1> groupedReturn{25};
    check(!prepareTrackAudioOutput(store, groupedReturn, 1).ok,
          "a return inside a group keeps that group's output boundary");
}

void testSendSnapshots() {
    section("N11 -- send rows are immutable and shared independently of tracks");
    Scratch scratch("sends");auto& store=*scratch.store;auto& db=store.db();
    db.exec("INSERT INTO project(id,name) VALUES(1,'Sends');"
        "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','A'),(2,'return','R'),(3,'audio','B'),(9,'master','Main');"
        "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,ord,gain_db,pan,pre_fader,enabled) VALUES"
        "(20,'track',1,'track',2,'send',5,-10.25,0.125,1,0),"
        "(10,'track',2,'track',3,'send',9,-150,0,0,1),"
        "(30,'track',1,'track',9,'main',0,0,0,0,1),"
        "(40,'track',1,'track',3,'sidechain',0,0,0,0,1);");
    const auto first=SnapshotBuilder::fromStore(store);
    check(first->sends.size()==2 && first->sends[0]->id==10 && first->sends[1]->id==20,
          "only sends, including disabled ones, are captured in routing-id order");
    const auto original=first->sends[1];
    check(original->sourceKind=="track" && original->sourceId==1 && original->destinationKind=="track" &&
          original->destinationId==2 && original->order==5 && original->gainDb==-10.25 &&
          original->pan==0.125 && original->preFader && !original->enabled,
          "every send control value and endpoint is captured");
    check(first->sends[0]->sourceId==2 && first->sends[0]->destinationId==3,
          "a return's send into an ordinary track is retained");
    auto prior=SnapshotBuilder::fromStore(store,*first);
    check(prior->sends==first->sends && SnapshotBuilder::sharedNodeCount(*first,*prior)==
          first->tracks.size()+first->sends.size()+1,"unchanged sends share nodes and count as shared structure");
    for(const char* edit:{"src_kind='hw_in'","src_id=99","dst_kind='device'","dst_id=900", "ord=6",
                         "gain_db=-10.2500000001","pan=0.25","pre_fader=0","enabled=1"}) {
        db.exec(std::string("UPDATE routing SET ")+edit+" WHERE id=20");
        auto next=SnapshotBuilder::fromStore(store,*prior);
        // Moving the last incoming send away changes the return's derived
        // legacy tap from Pre to empty/Post; its track must then be replaced.
        const bool movedAway=std::string_view(edit)=="dst_kind='device'";
        const bool sharedTracks=movedAway
            ? next->findTrack(2)!=prior->findTrack(2) && !next->findTrack(2)->returnSendTap->preFader &&
              !next->findTrack(2)->returnSendTap->explicitChoice && !next->findTrack(2)->returnSendTap->legacyMixed &&
              next->findTrack(1)==prior->findTrack(1) && next->findTrack(3)==prior->findTrack(3) && next->findTrack(9)==prior->findTrack(9)
            : next->tracks==prior->tracks;
        check(next->sends.size()==2 && next->sends[1]!=prior->sends[1] && next->sends[0]==prior->sends[0] &&
              sharedTracks && next->tempo==prior->tempo,
              std::string("send edits share unrelated nodes and refresh derived return taps: ")+edit);
        prior=std::move(next);
    }
    check(original->sourceKind=="track" && original->sourceId==1 && original->destinationKind=="track" &&
          original->destinationId==2 && original->order==5 && original->gainDb==-10.25 && original->pan==0.125 &&
          original->preFader && !original->enabled,"an older send snapshot is immutable after every edit");
    check(prior->sends[1]->gainDb==-10.2500000001,"send gain keeps SQL double precision");
    db.exec("UPDATE routing SET id=21 WHERE id=20");
    auto renamed=SnapshotBuilder::fromStore(store,*prior);
    check(renamed->sends[1]->id==21 && renamed->sends[1]!=prior->sends[1] && prior->sends[1]->id==20,
          "routing identity changes are visible without mutating an old node");
    db.exec("DELETE FROM routing WHERE id=10");
    auto removed=SnapshotBuilder::fromStore(store,*renamed);
    check(removed->sends.size()==1 && removed->sends[0]==renamed->sends[1],"deleting one send retains the other node");
    db.exec("INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind) "
            "VALUES(1099511627776,'track',1099511627777,'track',1099511627778,'send');"
            "UPDATE routing SET kind='send' WHERE id=30;");
    auto inserted=SnapshotBuilder::fromStore(store,*removed);
    check(inserted->sends.size()==3 && inserted->sends[0]==removed->sends[0] && inserted->sends[1]->id==30,
          "new send rows and a main-to-send change are included");
    check(inserted->sends[2]->id==1099511627776 && inserted->sends[2]->sourceId==1099511627777 &&
          inserted->sends[2]->destinationId==1099511627778,"routing and endpoint IDs retain all 64 bits");
    db.exec("UPDATE routing SET kind='cue' WHERE kind='send'");
    check(SnapshotBuilder::fromStore(store,*inserted)->sends.empty(),"rows that stop being sends disappear from the send snapshot");
}

void testTempoConversion() {
    section("tempo: ticks to seconds across a change");
    TempoMap m;
    m.events = {{0, 120.0, 0}};

    // At 120bpm a quarter note is 0.5s. ADI_PPQ ticks is one quarter.
    check(std::abs(m.ticksToSeconds(5765760) - 0.5) < 1e-9,
          "one quarter at 120bpm is 0.5s");
    check(std::abs(m.ticksToSeconds(4 * 5765760) - 2.0) < 1e-9, "a bar of 4/4 is 2s");
    check(m.ticksToSeconds(0) == 0.0, "tick 0 is time 0");

    // A tempo change partway. The naive conversion -- ticks * 60 / bpm / ppq
    // using one bpm -- gets this wrong, and only after the change, which is why
    // it survives casual testing.
    m.events = {{0, 120.0, 0}, {4 * 5765760, 60.0, 0}};
    check(std::abs(m.ticksToSeconds(4 * 5765760) - 2.0) < 1e-9,
          "up to the change is unaffected: 2s");
    check(std::abs(m.ticksToSeconds(8 * 5765760) - 6.0) < 1e-9,
          "four quarters at 120 then four at 60 is 2 + 4 = 6s, not 4s");
    check(std::abs(m.ticksToSeconds(8 * 5765760) - 4.0) > 1.0,
          "and emphatically not what a single-tempo conversion would give");

    check(m.bpmAt(0) == 120.0, "bpm before the change");
    check(m.bpmAt(6 * 5765760) == 60.0, "bpm after it");

    // Round trip.
    for (std::int64_t t : {0LL, 5765760LL, 4LL * 5765760, 10LL * 5765760}) {
        const auto sec = m.ticksToSeconds(t);
        const auto back = m.secondsToTicks(sec);
        check(back == t,
              "tick " + std::to_string(t) + " round-trips through seconds, got " +
                  std::to_string(back));
    }
    constexpr std::int64_t first = 2 * 5765760 + 53;
    constexpr std::int64_t second = 1920LL * 5765760 + 17;
    m.events = {{0,113.0,0}, {first,89.75,0}, {second,139.25,0}};
    bool exact = true, fractional = true;
    for (const std::int64_t start : {std::int64_t{1}, first - 512, second - 512}) {
        for (std::int64_t tick = start; tick < start + 1024; ++tick) {
            const auto previous = m.ticksToSeconds(tick - 1);
            const auto boundary = m.ticksToSeconds(tick);
            const auto upcoming = m.ticksToSeconds(tick + 1);
            exact = exact && m.secondsToTicks(boundary) == tick;
            fractional = fractional &&
                m.secondsToTicks(std::lerp(previous, boundary, .75)) == tick - 1 &&
                m.secondsToTicks(std::lerp(boundary, upcoming, .25)) == tick;
        }
    }
    check(exact, "exact tick boundaries round-trip across tempo steps and a long elapsed segment");
    check(fractional, "a genuinely fractional time still maps to its preceding tick");
}

void testSnapshotFromRealProject() {
    section("a snapshot of a real project");
    Scratch sc("real");
    if (!sc.store) return;
    auto& s = *sc.store;
    s.db().exec("INSERT INTO project(id,name,sample_rate) VALUES (1,'R',44100)");

    OpJournal j(s);
    OpRequest r;
    r.opType = "track.create";
    r.payload = {{"id", 1}, {"kind", "midi"}, {"name", "Keys"}};
    j.commit(r);
    r.opType = "clip.create";
    r.payload = {{"id", 5}, {"track", 1}, {"kind", "midi"}, {"pos", 5765760},
                 {"length", 23063040}};
    j.commit(r);
    r.opType = "track.setSolo";
    r.payload = {{"id", 1}, {"soloed", true}};
    j.commit(r);
    r.opType = "project.insertTempoEvent";
    r.payload = {{"pos", 0}, {"bpm", 90.0}};
    j.commit(r);

    const auto snap = SnapshotBuilder::fromStore(s);
    check(snap->sampleRate == 44100, "sample rate comes from the project");
    check(snap->tracks.size() == 1, "one track");
    check(snap->tracks[0]->name == "Keys", "with its name");
    check(snap->anySoloed(), "solo is visible to the engine");
    check(snap->tracks[0]->clips.size() == 1, "and its clip");
    check(snap->tracks[0]->clips[0]->posTicks == 5765760, "at the right position");
    check(snap->tempo && snap->tempo->bpmAt(0) == 90.0, "tempo came through");

    // A project with no tempo event still yields a usable map: the engine cannot
    // render a warning, so it assumes 120 rather than dividing by nothing.
    Scratch bare("bare");
    if (bare.store) {
        bare.store->db().exec("INSERT INTO project(id,name) VALUES (1,'B')");
        const auto b = SnapshotBuilder::fromStore(*bare.store);
        check(b->tempo && !b->tempo->events.empty(),
              "a project with no tempo events still has a map");
        check(b->tempo->bpmAt(0) == 120.0, "defaulting to 120 rather than dividing by 0");
    }
}

void testLinearClipSnapshot() {
    section("linear clips use the timeline projection and retain their native clock");
    Scratch sc("linear_clips");
    if(!sc.store)throw std::runtime_error("create linear clip snapshot fixture");
    auto& db=sc.store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Audio')");
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(5765760,60)");
    db.exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES"
            "(9,1,'audio',1441440,100),(3,1,'audio',2882880,100),(10,1,'audio',5765760,100)");
    db.exec("INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES"
            "(5,1,'audio',1,250000000,1500000000)");
    const auto before=SnapshotBuilder::fromStore(*sc.store);
    const auto& clips=before->tracks.front()->clips;
    if(clips.size()!=4)throw std::runtime_error("read all four timeline clips");
    check(clips[0]->id==9 && clips[1]->id==3 && clips[2]->id==5 && clips[3]->id==10,
          "mixed clip clocks sort by projected start and then ID");
    const auto findLinear=[](const Snapshot& snap) {
        for(const auto& clip:snap.tracks.front()->clips)
            if(clip->id==5)return clip;
        throw std::runtime_error("find linear clip");
    };
    const auto linear=findLinear(*before);
    check(linear->timeBase==1 && linear->posNs==250000000 && linear->lengthNs==1500000000 &&
          linear->posTicks==2882880 && linear->lengthTicks==10090080,
          "a linear clip spans the tempo change using its absolute start and end");

    const auto same=SnapshotBuilder::fromStore(*sc.store,*before);
    check(findLinear(*same)==linear,"unchanged native timing reuses the clip node");
    db.exec("UPDATE clips SET pos_ns=pos_ns+1,length_ns=length_ns+1 WHERE id=5");
    const auto moved=SnapshotBuilder::fromStore(*sc.store,*same);
    const auto movedLinear=findLinear(*moved);
    check(movedLinear!=linear && movedLinear->posNs==250000001 && movedLinear->lengthNs==1500000001 &&
          movedLinear->posTicks==linear->posTicks && movedLinear->lengthTicks==linear->lengthTicks,
          "a sub-tick native edit replaces a node with the same projected placement");
    check(linear->posNs==250000000 && linear->lengthNs==1500000000,
          "the retained snapshot preserves its original physical time");

    db.exec("UPDATE tempo_map SET bpm=90 WHERE pos_ticks=5765760");
    const auto reprojected=SnapshotBuilder::fromStore(*sc.store,*moved);
    const auto faster=findLinear(*reprojected);
    check(faster!=movedLinear && faster->posNs==movedLinear->posNs &&
          faster->lengthNs==movedLinear->lengthNs && faster->lengthTicks==13693680,
          "tempo edits reproject the end while keeping the native anchors");
    check(reprojected->tracks.front()->clips.front()==clips.front(),
          "tempo edits preserve an unchanged musical-time clip node");

    db.exec("UPDATE clips SET pos_ns=9223372036854775807,length_ns=1 WHERE id=5");
    const auto damaged=SnapshotBuilder::fromStore(*sc.store,*reprojected);
    check(findLinear(*damaged)->lengthTicks==0 && damaged->tracks.front()->clips.size()==4,
          "an unrepresentable native end does not overflow or hide its neighbors");
}

}  // namespace


// --- the device seam (engine/process.hpp) ---------------------------------

/// A synthetic driver. Exists so the seam is exercised without a sound card:
/// CI has none, and a test that needs one is a test that does not run.
void driveBlocks(adi::engine::BlockProcessor& p, double rate, std::int32_t maxFrames,
                 const std::vector<std::int32_t>& blocks) {
    p.prepare(rate, maxFrames);
    std::vector<float> l(static_cast<std::size_t>(maxFrames), 1.0f);
    std::vector<float> r(static_cast<std::size_t>(maxFrames), 1.0f);
    float* chans[2] = {l.data(), r.data()};
    std::int64_t t = 0;
    for (std::int32_t n : blocks) {
        adi::engine::AudioIo io;
        io.out = chans;
        io.numOut = 2;
        io.frames = n;
        io.streamTimeSamples = t;
        p.process(io);
        t += n;
    }
    p.release();
}

void testDeviceSeam() {
    section("engine/process.hpp -- the seam a device drives");
    using namespace adi::engine;

    SilenceProcessor sp;
    // Deliberately NOT all maxFrames. A driver may hand over fewer than the
    // maximum and routinely does, and anything that sizes work from maxFrames
    // at call time only breaks on the one driver that varies it.
    driveBlocks(sp, 48000.0, 4096, {4096, 4096, 1, 512, 4095, 4096});

    check(sp.prepareCount() == 1 && sp.releaseCount() == 1,
          "prepare and release are paired");
    check(sp.sampleRate() == 48000.0 && sp.maxFrames() == 4096,
          "the granted rate and size reach the processor (ADR-0049)");
    check(sp.callbacks() == 6, "every block arrived");
    check(sp.frames() == 4096 + 4096 + 1 + 512 + 4095 + 4096,
          "and every frame, including the short ones");
    check(sp.widestBlock() == 4096, "nothing exceeded the granted maximum");

    // Silence means silence. The buffer arrives full of 1.0f above, so a
    // processor that leaves it alone fails here -- which is the point: an
    // untouched output buffer is a driver's uninitialised memory reaching
    // somebody's monitors, and it is loud.
    {
        SilenceProcessor s2;
        std::vector<float> buf(64, 1.0f);
        float* chans[1] = {buf.data()};
        s2.prepare(48000.0, 64);
        AudioIo io;
        io.out = chans;
        io.numOut = 1;
        io.frames = 64;
        s2.process(io);
        bool cleared = true;
        for (float v : buf) if (v != 0.0f) cleared = false;
        check(cleared, "SilenceProcessor writes zeros rather than leaving the buffer");
    }

    // A device that fails to open calls release() without prepare(). It must
    // not be undefined behaviour to do so.
    {
        SilenceProcessor s3;
        s3.release();
        check(s3.releaseCount() == 1 && s3.prepareCount() == 0,
              "release without a preceding prepare is legal");
    }

    // A null channel is what a driver gives for an output it did not provide.
    {
        SilenceProcessor s4;
        s4.prepare(48000.0, 64);
        float* chans[2] = {nullptr, nullptr};
        AudioIo io;
        io.out = chans;
        io.numOut = 2;
        io.frames = 64;
        s4.process(io);
        check(s4.callbacks() == 1, "a null output channel is skipped, not dereferenced");
    }

    static_assert(noexcept(std::declval<BlockProcessor&>().process(
                      std::declval<const AudioIo&>())),
                  "process must be noexcept: an exception crossing a driver "
                  "callback is UB on every platform we target");
}

int main() {
    // Unbuffered, so the last line before a crash survives. On Windows a
    // crashing test binary loses its whole block-buffered stdout, and the
    // harness then prints a blank line where a failure should be -- which is
    // how adi_device_tests' 383 KB overrun looked like a harness glitch for
    // two runs before anyone ran the binary directly.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("adi_engine_tests -- ADR-0010 / ADR-0019, the snapshot handoff\n\n");
    try {
        testPublishAndRead();
        testStrictlyGreater();
        testConcurrentHandoff();
        testStructuralSharing();
        testTakeLaneSnapshot();
        testWindowMetadata();
        testSendSnapshots();
        testTrackDelaySnapshot();
    testTrackAudioOutputEdit();
        testRecordingSnapshot();
        testTempoConversion();
        testSnapshotFromRealProject();
        testLinearClipSnapshot();
        testDeviceSeam();
    } catch (const std::exception& e) {
        std::printf("\nFAILED -- exception escaped: %s\n", e.what());
        return 1;
    }
    std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks,
                g_failures);
    return g_failures ? 1 : 0;
}
