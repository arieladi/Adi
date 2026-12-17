// SPDX-License-Identifier: GPL-3.0-or-later
//
// The session, end to end: a real .adi written through the op registry, read
// back, its devices resolved through an injected loader, played through the
// BlockProcessor contract at every block size the engine supports, edited and
// refreshed. ADR-0122.
//
// No JUCE. The loader here hands back a fake that halves its input and counts
// what the session does to it, which is what lets these checks say "the same
// instance, prepared again, never reloaded" as numbers rather than as a
// sentence. The JUCE half -- a driver callback reaching `Session::process`,
// a real VST3 behind the loader -- is `adi_play`, and it is checked by ear.

#include "temp_directory.hpp"

#include "adi/engine/midi_hardware.hpp"
#include "adi/engine/session.hpp"
#include "adi/history.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/track_audio_output.hpp"
#include "adi/track_audio_input.hpp"

#include <array>
#include <cmath>
#include <map>
#include <SQLiteCpp/SQLiteCpp.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace adi;
using namespace adi::engine;

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& what) {
    ++g_checks;
    if (!cond) { ++g_failures; std::printf("  FAIL  %s\n", what.c_str()); }
}

void eqi(long long got, long long want, const std::string& what) {
    ++g_checks;
    if (got != want) {
        ++g_failures;
        std::printf("  FAIL  %s\n          got %lld, want %lld\n", what.c_str(), got, want);
    }
}

void section(const char* s) { std::printf("[%s]\n", s); }

// ---------------------------------------------------------------------------
// The fake plugin, and the loader that hands it out
// ---------------------------------------------------------------------------

/// Halves its input. Counts every call the session makes on it, so "not
/// reloaded" and "prepared again at the new size" are assertable.
class HalfDevice final : public device::DeviceInstance {
public:
    explicit HalfDevice(device::DeviceIdentity id) : id_(std::move(id)) {}

    [[nodiscard]] const device::DeviceIdentity& identity() const noexcept override { return id_; }
    [[nodiscard]] bool loaded() const noexcept override { return true; }
    [[nodiscard]] std::int64_t tailSamples() const noexcept override { return 0; }

    void prepare(double sampleRate, std::int32_t maxFrames) override {
        ++prepares;
        lastRate = sampleRate;
        lastFrames = maxFrames;
        prepared = true;
    }
    void release() override {
        ++releases;
        prepared = false;
    }
    [[nodiscard]] bool wantsDeviceTransport() const noexcept override { return wantsClock; }
    void process(const NodeIo& io) noexcept override {
        if (!prepared) ++unpreparedBlocks;
        if (io.deviceTransport != nullptr) {
            sawPlaying = io.deviceTransport->playing;
            sawRecording = io.deviceTransport->recording;
        }
        for (std::int32_t c = 0; c < io.channels; ++c) {
            float* o = io.out[c] + io.blockOffset;
            const float* i = (io.in != nullptr && io.in[c] != nullptr)
                                 ? io.in[c] + io.blockOffset : nullptr;
            for (std::int32_t k = 0; k < io.frames; ++k)
                o[k] = (i != nullptr ? i[k] : 0.0f) * 0.5f;
        }
    }
    bool loadState(const std::string& role, const std::vector<std::uint8_t>& b) override {
        statesSeen.push_back(role);
        lastState = b;
        if (role != "chunk") return false;   // a plugin that knows one role
        values["gain"] = 0.5;                // and whose chunk carries gain at 0.5
        return true;
    }
    bool setExpressionRoute(engine::RouteChoice c) override {
        routes.push_back(c);
        return acceptRoutes;
    }
    [[nodiscard]] device::ParamValue getParam(const std::string& paramId) const noexcept override {
        const auto it = values.find(paramId);
        return device::ParamValue::fromNormalized(it == values.end() ? 0.0 : it->second);
    }
    bool setParam(const std::string& paramId, const device::ParamValue& v) override {
        paramsSet.push_back(paramId);
        values[paramId] = v.normalized;
        return true;
    }

    int prepares = 0;
    int releases = 0;
    int unpreparedBlocks = 0;
    double lastRate = 0.0;
    std::int32_t lastFrames = 0;
    bool prepared = false;
    std::vector<std::string> statesSeen;
    std::vector<std::uint8_t> lastState;
    std::vector<std::string> paramsSet;
    std::map<std::string, double> values;
    std::vector<engine::RouteChoice> routes;
    bool acceptRoutes = true;
    bool wantsClock = false, sawPlaying = false, sawRecording = false; // SC-333

private:
    device::DeviceIdentity id_;
};

struct Loader {
    int calls = 0;
    bool acceptRoutes = true;   ///< ADR-0149: false makes a device that cannot take a route
    bool ghostInstalled = false;  ///< SC-318: the absent plug-in installed since the open
    bool clocked = false;         ///< SC-333: the devices made ask for the transport
    std::vector<HalfDevice*> made;
    std::vector<std::string> asked;

    DeviceLoader fn() {
        return [this](const DeviceRequest& rq, std::string& err)
                   -> std::unique_ptr<device::DeviceInstance> {
            ++calls;
            asked.push_back(rq.ref != nullptr ? rq.ref->uid : "<no ref>");
            if (rq.ref != nullptr && (rq.ref->uid == "adi.test.half" ||
                                      (ghostInstalled && rq.ref->uid == "adi.test.absent"))) {
                device::DeviceIdentity id;
                id.format = rq.ref->format;
                id.uid = rq.ref->uid;
                id.name = rq.ref->name;
                auto d = std::make_unique<HalfDevice>(id);
                d->acceptRoutes = acceptRoutes;
                d->wantsClock = clocked;
                made.push_back(d.get());
                return d;
            }
            err = "not installed on this machine";
            return nullptr;
        };
    }
};

class ToneNode final : public Node {
public:
    explicit ToneNode(float v) : v_(v) {}
    void process(const NodeIo& io) noexcept override {
        for (std::int32_t c = 0; c < io.channels; ++c) {
            float* o = io.out[c] + io.blockOffset;
            for (std::int32_t i = 0; i < io.frames; ++i) o[i] = v_;
        }
    }
    [[nodiscard]] const char* name() const noexcept override { return "tone"; }
private:
    float v_;
};

struct Out {
    std::vector<float> l, r;
    std::vector<float*> ptrs;
    explicit Out(std::int32_t n)
        : l(static_cast<std::size_t>(n), -7.0f), r(static_cast<std::size_t>(n), -7.0f) {
        ptrs = {l.data(), r.data()};
    }
    float first() const { return l.front(); }
    float last() const { return l.back(); }
};

AudioIo makeIo(Out& o, std::int32_t frames) {
    AudioIo io;
    io.out = o.ptrs.data();
    io.numOut = 2;
    io.frames = frames;
    return io;
}

// ---------------------------------------------------------------------------
// The project
// ---------------------------------------------------------------------------

bool commits(OpJournal& j, const OpRequest& r, const std::string& what) {
    const CommitResult res = j.commit(r);
    check(res.ok, what + ": " + res.error);
    return res.ok;
}

/// Three tracks, two chains, one rack with a nested chain, one plugin the
/// loader has and one it does not:
///
///   Keys (1):  Warm [half]  ->  Ghost [absent; params + state]
///   Bass (2):  Off  [half, disabled]  ->  Rack [rack] { Nested [half] }
///   Master (9)
std::unique_ptr<Store> makeProject(const fs::path& file) {
    StoreError e = StoreError::Ok;
    auto store = Store::createEmpty(file, e);
    check(store != nullptr, "created the project");
    if (!store) return nullptr;

    OpJournal j(*store);
    OpRequest r;
    r.opType = "track.create";
    r.payload = {{"id", 1}, {"kind", "midi"}, {"name", "Keys"}};
    commits(j, r, "Keys");
    r.payload = {{"id", 2}, {"kind", "audio"}, {"name", "Bass"}, {"index", 1}};
    commits(j, r, "Bass");
    r.payload = {{"id", 9}, {"kind", "master"}, {"name", "Master"}, {"index", 2}};
    commits(j, r, "Master");

    // plugin_refs and state_blobs have no op of their own (the former is a
    // normalisation table; the latter is content-addressed), so they are
    // written directly, as an importer would.
    try {
        store->db().exec(
            "INSERT INTO plugin_refs(id, format, uid, vendor, name, version, subtype) VALUES "
            "(1, 'vst3', 'adi.test.half',   'ADI', 'Half',   '1.0', 'effect'), "
            "(2, 'vst3', 'adi.test.absent', 'ADI', 'Absent', '1.0', 'effect')");
        SQLite::Statement st(store->db(),
            "INSERT INTO state_blobs(hash_blake3, data, size_bytes) VALUES (?, ?, ?)");
        const unsigned char bytes[4] = {1, 2, 3, 4};
        st.bind(1, "h1");
        st.bind(2, bytes, 4);
        st.bind(3, 4);
        st.exec();
    } catch (const std::exception& ex) {
        check(false, std::string("seeding plugin_refs/state_blobs: ") + ex.what());
        return nullptr;
    }

    r.opType = "chain.create";
    r.payload = {{"id", 10}, {"track", 1}};
    commits(j, r, "chain on Keys");
    r.payload = {{"id", 20}, {"track", 2}};
    commits(j, r, "chain on Bass");

    r.opType = "device.insert";
    r.payload = {{"id", 100}, {"chain", 10}, {"ord", 0}, {"ref", 1}, {"name", "Warm"}};
    commits(j, r, "Warm");
    r.payload = {{"id", 101}, {"chain", 10}, {"ord", 1}, {"ref", 2}, {"name", "Ghost"},
                 {"params", nlohmann::json::array({
                      {{"param", "cutoff"}, {"name", "Cutoff"}, {"norm", 0.25},
                       {"real", 440.0}, {"unit", "Hz"}}})},
                 {"state", nlohmann::json::array({{{"role", "chunk"}, {"hash", "h1"}}})}};
    commits(j, r, "Ghost");
    r.payload = {{"id", 200}, {"chain", 20}, {"ord", 5}, {"ref", 1}, {"name", "Off"},
                 {"enabled", false}};
    commits(j, r, "Off");
    r.payload = {{"id", 205}, {"chain", 20}, {"ord", 9}, {"name", "Rack"}, {"rack", true}};
    commits(j, r, "Rack");

    r.opType = "chain.create";
    r.payload = {{"id", 40}, {"device", 205}};
    commits(j, r, "the rack's chain");
    r.opType = "device.insert";
    r.payload = {{"id", 300}, {"chain", 40}, {"ord", 0}, {"ref", 1}, {"name", "Nested"}};
    commits(j, r, "Nested");
    return store;
}

bool mentions(const std::vector<std::string>& problems, const std::string& needle) {
    for (const std::string& p : problems)
        if (p.find(needle) != std::string::npos) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

void testAProjectLoadsAndPlays() {
    const adi::test::TempDirectory scratch("session", "loads");
    section("ADR-0122 -- a .adi loads, its devices resolve, and audio reaches the master");
    auto store = makeProject(scratch.path() / "p.adi");
    if (!store) return;

    Loader loader;
    Session s;
    ToneNode tone(0.5f);
    s.setSourcesFor([&](std::int64_t id) {
        return id == 1 ? std::vector<Node*>{&tone} : std::vector<Node*>{};
    });

    SessionSpec spec;
    spec.sampleRate = 48000.0;
    spec.maxFrames = 512;
    check(s.load(*store, loader.fn(), spec), "load: " + s.error());
    check(s.loaded(), "the session reports loaded");
    check(s.model().problems.empty(), "every table read cleanly");

    // --- what was resolved --------------------------------------------------
    eqi(loader.calls, 3, "the loader was asked three times: Warm, Ghost, Off -- not the rack, not Nested");
    eqi(s.stats().loaded, 2, "two instances");
    eqi(s.stats().placeholders, 1, "one placeholder");
    eqi(s.stats().skipped, 2, "the rack and its nested device are skipped, and counted");
    eqi(static_cast<long long>(s.entryCount()), 3, "three entries");
    check(mentions(s.problems(), "devices#205 (Rack): a rack; not realised yet (ADR-0060)"),
          "the rack is named as not realised");
    check(mentions(s.problems(), "devices#300 (Nested): inside a rack's chain"),
          "the nested device is named too");
    check(mentions(s.problems(), "devices#101 (Ghost): kept as a placeholder (ADR-0011): "
                                 "not installed on this machine"),
          "the placeholder says why");

    // --- the chains follow the rows -----------------------------------------
    const std::vector<device::DeviceNode*> keys = s.chainFor(1);
    eqi(static_cast<long long>(keys.size()), 2, "Keys has two devices");
    check(keys.size() == 2 && keys[0] == s.nodeFor(100) && keys[1] == s.nodeFor(101),
          "in ord order: Warm then Ghost");
    const std::vector<device::DeviceNode*> bass = s.chainFor(2);
    eqi(static_cast<long long>(bass.size()), 1, "Bass has one realised device (the rack is not one)");
    check(bass.size() == 1 && bass[0] == s.nodeFor(200), "and it is Off");
    check(s.chainFor(9).empty(), "the master has none");
    check(s.chainFor(0).empty(), "track 0 is nothing");

    // --- the placeholder (ADR-0011, SPEC 7.1) --------------------------------
    device::DeviceInstance* ghost = s.instanceFor(101);
    check(ghost != nullptr && !ghost->loaded(), "Ghost is a placeholder");
    check(s.nodeFor(101) != nullptr && s.nodeFor(101)->bypassed(), "and its node is bypassed");
    if (ghost != nullptr) {
        eqi(ghost->paramCount(), 1, "it carries its one mirrored parameter");
        const device::ParamValue v = ghost->getParam("cutoff");
        check(v.hasReal && v.real == 440.0 && v.normalized == 0.25,
              "and answers with the mirrored value, real and normalised");
        const auto roles = ghost->stateRoles();
        check(roles.size() == 1 && roles[0] == "chunk", "its state role is kept");
        const auto bytes = ghost->saveState("chunk");
        check(bytes == std::vector<std::uint8_t>{1, 2, 3, 4}, "byte for byte");
        check(ghost->identity().uid == "adi.test.absent" && ghost->identity().format == "vst3",
              "it knows what it stands in for");
    }
    const Session::Entry* ge = s.entryFor(101);
    check(ge != nullptr && ge->placeholder && ge->trackId == 1 && ge->name == "Ghost",
          "the entry records placeholder, track and name");

    // --- the loaded ones ----------------------------------------------------
    check(s.nodeFor(200) != nullptr && s.nodeFor(200)->bypassed(), "Off is bypassed: enabled = 0");
    check(s.nodeFor(100) != nullptr && !s.nodeFor(100)->bypassed(), "Warm is not");
    check(loader.made.size() == 2 && loader.made[0]->prepares == 1 &&
              loader.made[0]->lastRate == 48000.0 && loader.made[0]->lastFrames == 512,
          "Warm was prepared once, at the spec's format, by the first graph");
    eqi(s.stats().statesLoaded, 0, "no state stream loaded (Warm and Off have none)");
    eqi(s.stats().paramsApplied, 0, "and no parameter mirror was applied to them");

    // --- audio --------------------------------------------------------------
    eqi(s.graph().stats().published, 1, "one graph published");
    Out o(512);
    AudioIo io = makeIo(o, 512);
    s.process(io);
    check(o.first() == 0.25f && o.last() == 0.25f,
          "the tone reaches the master THROUGH Warm (halved) and Ghost (bypassed): got " +
              std::to_string(o.first()));
    eqi(loader.made[0]->unpreparedBlocks, 0, "nothing processed an unprepared device");
}

void testRateChangeKeepsThePlace() {
    const adi::test::TempDirectory scratch("session", "rate-place");
    section("SC-382 -- a sample-rate change keeps the song where it was, in time");
    auto store = makeProject(scratch.path() / "p.adi");
    if (!store) return;
    Loader loader;
    Session s;
    SessionSpec spec;
    spec.sampleRate = 44100.0;
    spec.maxFrames = 512;
    check(s.load(*store, loader.fn(), spec), "load: " + s.error());
    s.transport().locate(static_cast<std::int64_t>(4.01 * 44100.0));
    s.transport().play();
    s.prepare(96000.0, 512);
    eqi(s.transport().position(), std::llround(4.01 * 96000.0), "4.01 s at 44.1 kHz is 4.01 s at 96 kHz");
    check(s.transport().playing(), "and it goes on playing");
    s.prepare(96000.0, 256);
    eqi(s.transport().position(), std::llround(4.01 * 96000.0), "a block size change alone moves nothing");
    s.prepare(48000.0, 256);
    eqi(s.transport().position(), std::llround(4.01 * 48000.0), "and back down, still 4.01 s");
}

void testBlockSizeChangesWithoutReload() {
    const adi::test::TempDirectory scratch("session", "resize");
    section("ADR-0042 d5 / ADR-0122 d3 -- a format change rebuilds; it never reloads");
    auto store = makeProject(scratch.path() / "p.adi");
    if (!store) return;

    Loader loader;
    Session s;
    ToneNode tone(0.5f);
    s.setSourcesFor([&](std::int64_t id) {
        return id == 1 ? std::vector<Node*>{&tone} : std::vector<Node*>{};
    });
    SessionSpec spec;
    spec.sampleRate = 48000.0;
    spec.maxFrames = 512;
    check(s.load(*store, loader.fn(), spec), "load: " + s.error());
    HalfDevice* warm = loader.made.empty() ? nullptr : loader.made[0];
    if (warm == nullptr) return;
    device::DeviceInstance* warmInst = s.instanceFor(100);

    // The device ran on the first graph -- otherwise the audio thread never
    // swaps to it, and the second publish is the FIRST swap (host.hpp: two
    // rebuilds between blocks skip a graph that never ran).
    {
        Out o0(512);
        AudioIo io0 = makeIo(o0, 512);
        s.process(io0);
        check(o0.first() == 0.25f, "plays at 512 first");
    }

    // The driver granted something else.
    s.prepare(48000.0, 2048);
    eqi(s.stats().formatChanges, 1, "one format change");
    eqi(s.graph().stats().published, 2, "a second graph was published");
    eqi(loader.calls, 3, "the loader was NOT asked again");
    check(s.instanceFor(100) == warmInst, "the same instance is behind Warm");
    eqi(warm->prepares, 2, "prepared again");
    eqi(warm->lastFrames, 2048, "at the new size");
    eqi(warm->releases, 0, "and not released in between -- a rebuild is not a stop");

    Out o(2048);
    AudioIo io = makeIo(o, 2048);
    s.process(io);
    eqi(s.graph().stats().swaps, 2, "the audio thread picked up the new graph");
    check(o.first() == 0.25f && o.last() == 0.25f,
          "and it plays at 2048: got " + std::to_string(o.first()) + " / " +
              std::to_string(o.last()));

    // Every size the engine supports (ADR-0102), in one session, no reload.
    const std::int32_t sizes[] = {32, 64, 128, 256, 512, 1024, 2048, 4096};
    long long published = s.graph().stats().published;
    for (const std::int32_t n : sizes) {
        s.prepare(48000.0, n);
        ++published;
        Out on(n);
        AudioIo ion = makeIo(on, n);
        s.process(ion);
        check(on.first() == 0.25f && on.last() == 0.25f,
              "plays at " + std::to_string(n) + ": got " + std::to_string(on.first()));
        eqi(warm->lastFrames, n, "Warm prepared at " + std::to_string(n));
    }
    eqi(s.graph().stats().published, published, "one graph per size");
    eqi(loader.calls, 3, "still three loader calls after eight sizes");
    eqi(s.stats().formatChanges, 9, "nine format changes");

    // Same format again: a restart the user did not ask to hear.
    s.prepare(48000.0, 4096);
    eqi(s.graph().stats().published, published, "prepare at the SAME format publishes nothing");
    eqi(s.stats().prepares, 10, "though it was counted");
    eqi(s.stats().formatChanges, 9, "and not as a change");

    // Stop, then start at the same format: that IS a rebuild, because the
    // devices were released and the guard would otherwise leave them so.
    s.release();
    eqi(warm->releases, 1, "release reached the plugin");
    s.prepare(48000.0, 4096);
    eqi(s.graph().stats().published, published + 1, "a prepare after release rebuilds");
    eqi(warm->prepares, 11, "and prepares the plugin again");
    Out o2(4096);
    AudioIo io2 = makeIo(o2, 4096);
    s.process(io2);
    check(o2.first() == 0.25f, "and it plays again: got " + std::to_string(o2.first()));
    eqi(warm->unpreparedBlocks, 0, "no block ever reached an unprepared device");

    // The retired graphs are freed by the tick, once the reader has moved past.
    const long long before = s.graph().stats().reclaimed;
    s.tick(1000);
    check(s.graph().stats().reclaimed > before,
          "tick collects retired graphs: " + std::to_string(s.graph().stats().reclaimed));
}

void testRefreshFollowsTheRows() {
    const adi::test::TempDirectory scratch("session", "refresh");
    section("ADR-0122 d1 -- an edit re-read is a new chain from the rows, on the same instances");
    auto store = makeProject(scratch.path() / "p.adi");
    if (!store) return;

    Loader loader;
    Session s;
    ToneNode tone(0.5f);
    s.setSourcesFor([&](std::int64_t id) {
        return id == 1 ? std::vector<Node*>{&tone} : std::vector<Node*>{};
    });
    SessionSpec spec;
    check(s.load(*store, loader.fn(), spec), "load: " + s.error());
    device::DeviceInstance* warm = s.instanceFor(100);
    device::DeviceInstance* off = s.instanceFor(200);

    OpJournal j(*store);
    OpRequest r;

    // A device inserted AHEAD of an existing one, by ord.
    r.opType = "device.insert";
    r.payload = {{"id", 201}, {"chain", 20}, {"ord", 1}, {"ref", 1}, {"name", "New"}};
    commits(j, r, "New on Bass at ord 1");
    check(s.refresh(*store), "refresh: " + s.error());
    eqi(loader.calls, 4, "only the new row went through the loader");
    check(s.instanceFor(200) == off && s.instanceFor(100) == warm,
          "the existing instances are the same objects");
    const auto bass = s.chainFor(2);
    check(bass.size() == 2 && bass[0] == s.nodeFor(201) && bass[1] == s.nodeFor(200),
          "Bass is New (ord 1) then Off (ord 5) -- row order, not insertion order");

    // A flag flipped.
    r.opType = "device.setEnabled";
    r.payload = {{"id", 200}, {"enabled", true}};
    commits(j, r, "Off enabled");
    check(s.refresh(*store), "refresh: " + s.error());
    check(s.nodeFor(200) != nullptr && !s.nodeFor(200)->bypassed(), "Off is no longer bypassed");

    // A device removed: retired, not destroyed, and out of the chain.
    r.opType = "device.remove";
    r.payload = {{"id", 100}};
    commits(j, r, "Warm removed");
    check(s.refresh(*store), "refresh: " + s.error());
    eqi(s.stats().retired, 1, "one retired");
    const Session::Entry* we = s.entryFor(100);
    check(we != nullptr && we->retired && we->trackId == 0, "Warm's entry says retired");
    eqi(static_cast<long long>(s.devices().deviceCount()), 4, "the host still holds four instances");
    const auto keys = s.chainFor(1);
    check(keys.size() == 1 && keys[0] == s.nodeFor(101), "Keys is Ghost alone");
    Out o(512);
    AudioIo io = makeIo(o, 512);
    s.process(io);
    check(o.first() == 0.5f, "the tone now passes Ghost undivided: got " + std::to_string(o.first()));

    // ...and undone: the row returns, and finds ITS instance waiting.
    r.opType = "device.insert";
    r.payload = {{"id", 100}, {"chain", 10}, {"ord", 0}, {"ref", 1}, {"name", "Warm"}};
    commits(j, r, "Warm back");
    check(s.refresh(*store), "refresh: " + s.error());
    eqi(s.stats().retired, 0, "nothing retired now");
    eqi(loader.calls, 4, "and the loader was not asked -- the instance was kept");
    check(s.instanceFor(100) == warm, "the same Warm, state and all");
    Out o2(512);
    AudioIo io2 = makeIo(o2, 512);
    s.process(io2);
    check(o2.first() == 0.25f, "and it halves again: got " + std::to_string(o2.first()));

    // A second load on the same session is refused, not stacked.
    check(!s.load(*store, loader.fn(), spec), "a second load is refused");
    check(s.error().find("already loaded") != std::string::npos, "and says so");
}

void testStateAndTheMirror() {
    const adi::test::TempDirectory scratch("session", "state");
    section("SPEC 7.1, ADR-0142 -- state loads first; a row the chunk disagrees with is newer, and goes on top");
    auto store = makeProject(scratch.path() / "p.adi");
    if (!store) return;

    // Give Warm a state stream AND a mirror; give Off only a mirror.
    OpJournal j(*store);
    OpRequest r;
    r.opType = "device.remove";
    r.payload = {{"id", 100}};
    commits(j, r, "Warm out");
    r.opType = "device.insert";
    r.payload = {{"id", 100}, {"chain", 10}, {"ord", 0}, {"ref", 1}, {"name", "Warm"},
                 {"params", nlohmann::json::array({{{"param", "gain"}, {"norm", 0.5}},
                                                   {{"param", "mix"}, {"norm", 0.8}}})},
                 {"state", nlohmann::json::array({{{"role", "chunk"}, {"hash", "h1"}},
                                                  {{"role", "controller"}, {"hash", "h1"}}})}};
    commits(j, r, "Warm back with state and a mirror");
    r.opType = "device.remove";
    r.payload = {{"id", 200}};
    commits(j, r, "Off out");
    r.opType = "device.insert";
    r.payload = {{"id", 200}, {"chain", 20}, {"ord", 5}, {"ref", 1}, {"name", "Off"},
                 {"params", nlohmann::json::array({{{"param", "gain"}, {"norm", 0.5}},
                                                   {{"param", "mix"}, {"norm", 1.0}}})}};
    commits(j, r, "Off back with a mirror only");

    Loader loader;
    Session s;
    check(s.load(*store, loader.fn(), SessionSpec{}), "load: " + s.error());
    HalfDevice* warm = nullptr;
    HalfDevice* off = nullptr;
    for (HalfDevice* d : loader.made) {
        if (!d->statesSeen.empty()) warm = d;
        else off = d;
    }
    check(warm != nullptr && off != nullptr, "both fakes were made");
    if (warm == nullptr || off == nullptr) return;

    check(warm->statesSeen.size() == 2, "Warm was offered both roles");
    check(warm->lastState == std::vector<std::uint8_t>{1, 2, 3, 4}, "with the blob's bytes");
    eqi(s.stats().statesLoaded, 1, "one role was accepted (the fake knows 'chunk')");
    check(mentions(s.problems(), "devices#100 (Warm): the plugin refused its 'controller' state"),
          "the refused role is named");
    // ADR-0142: the chunk carries gain at 0.5, as the row does -- not pushed.
    // The mix row disagrees with it, so it is an edit made after the chunk
    // was taken, and it goes on top.
    check(warm->paramsSet.size() == 1 && warm->paramsSet[0] == "mix",
          "Warm: only the row its chunk disagrees with was pushed on top of its state");
    check(std::fabs(warm->getParam("mix").normalized - 0.8) < 1e-9, "Warm's mix is the row's 0.8");
    eqi(s.stats().paramsMatched, 1, "the row the chunk agreed with is counted as matched");
    check(off->paramsSet.size() == 2 && off->paramsSet[0] == "gain" && off->paramsSet[1] == "mix",
          "Off, with no state, got its mirror");
    eqi(s.stats().paramsApplied, 3, "counted: Warm's mix and Off's two");
}

void testAProjectWithoutAMasterIsRefusedNotCrashed() {
    const adi::test::TempDirectory scratch("session", "nomaster");
    section("no master -- the plan has no output, the session says so, and process writes silence");
    StoreError e = StoreError::Ok;
    auto store = Store::createEmpty(scratch.path() / "m.adi", e);
    check(store != nullptr, "created");
    if (!store) return;
    OpJournal j(*store);
    OpRequest r;
    r.opType = "track.create";
    r.payload = {{"id", 1}, {"kind", "audio"}, {"name", "Only"}};
    commits(j, r, "one track");

    Loader loader;
    Session s;
    check(!s.load(*store, loader.fn(), SessionSpec{}), "load refuses");
    check(s.error().find("master") != std::string::npos, "and names the master: " + s.error());
    check(s.loaded(), "the project is still loaded (a fix and a refresh can follow)");
    Out o(256);
    AudioIo io = makeIo(o, 256);
    s.process(io);
    check(o.first() == 0.0f && o.last() == 0.0f, "process writes silence, not the sentinel");

    // Fix it, refresh, play.
    r.payload = {{"id", 9}, {"kind", "master"}, {"name", "Master"}, {"index", 1}};
    commits(j, r, "a master");
    check(s.refresh(*store), "refresh after the fix: " + s.error());
    eqi(s.graph().stats().published, 1, "and now a graph exists");
}

void testNothingLoadedIsSilence() {
    section("an empty session is a silent processor, at any size");
    Session s;
    s.prepare(48000.0, 512);
    Out o(512);
    AudioIo io = makeIo(o, 512);
    s.process(io);
    check(o.first() == 0.0f && o.last() == 0.0f, "silence");
    eqi(s.graph().stats().published, 0, "nothing was built");
    check(!s.rebuild() && s.error() == "no project loaded", "rebuild refuses with a reason");
}

void testTheExpressionRoute() {
    const adi::test::TempDirectory scratch("session", "route");
    section("ADR-0146, ADR-0149 -- the project's route, applied at load and on every refresh; never the registry's");
    auto store = makeProject(scratch.path() / "p.adi");
    if (!store) return;
    OpJournal j(*store);
    OpRequest r;
    r.opType = "device.setExpressionRoute";
    r.payload = {{"dev", 100}, {"route", "mpe_midi"}};
    commits(j, r, "Warm on MPE over MIDI");

    Loader loader;
    Session s;
    check(s.load(*store, loader.fn(), SessionSpec{}), "load: " + s.error());
    HalfDevice* warm = nullptr;
    HalfDevice* off = nullptr;
    for (HalfDevice* d : loader.made)
        if (s.instanceFor(100) == d) warm = d;
        else off = d;
    check(warm != nullptr, "Warm was made");
    if (warm == nullptr) return;
    check(warm->routes.size() == 1 && warm->routes[0] == engine::RouteChoice::MpeMidi,
          "Warm was asked for MPE over MIDI, once, at load");
    check(off == nullptr || off->routes.empty(), "a device with no row is left on Auto: nothing asked");
    eqi(s.stats().routesApplied, 1, "counted");

    r.payload = {{"dev", 100}, {"route", "plain"}};
    commits(j, r, "then plain");
    check(s.refresh(*store), "refresh: " + s.error());
    check(warm->routes.size() == 2 && warm->routes[1] == engine::RouteChoice::Plain, "a refresh applies the new route");
    check(s.refresh(*store), "refresh again");
    check(warm->routes.size() == 2, "and an unchanged route is not asked again");
    r.payload = {{"dev", 100}, {"route", nullptr}};
    commits(j, r, "back to Auto");
    check(s.refresh(*store), "refresh");
    check(warm->routes.size() == 3 && warm->routes[2] == engine::RouteChoice::Auto, "clearing the row asks for Auto");
}

void testARouteADeviceCannotTake() {
    const adi::test::TempDirectory scratch("session", "route_refused");
    section("SPEC 7.5 -- a device that cannot take the recorded route plays on, the row is kept, and it is said");
    auto store = makeProject(scratch.path() / "p.adi");
    if (!store) return;
    OpJournal j(*store);
    OpRequest r;
    r.opType = "device.setExpressionRoute";
    r.payload = {{"dev", 100}, {"route", "note_expression"}};
    commits(j, r, "Warm on note expression");
    Loader loader;
    loader.acceptRoutes = false;
    Session s;
    check(s.load(*store, loader.fn(), SessionSpec{}), "load: " + s.error());
    eqi(s.stats().routesRefused, 1, "refused, and counted");
    check(mentions(s.problems(), "devices#100 (Warm): the project plays it on route 'note_expression', which this device cannot take"),
          "and named");
    SQLite::Statement st(store->db(), "SELECT route FROM device_expression_routes WHERE device_id = 100");
    check(st.executeStep() && st.getColumn(0).getString() == "note_expression", "the row is kept");
}

void testTempoRampTransport() {
    section("TM-TT-01 -- metronome and external tempo share the integrated ramp");
    test::TempDirectory scratch("session","tempo_ramp");
    StoreError error{};
    auto store = Store::createEmpty(scratch.path() / "ramp.adi",error);
    if (!store) {
        check(false,"create ramp fixture");
        return;
    }
    store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(9,'master','Main');"
                     "INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,90,2,1),(23063040,210,0,0);"
                     "INSERT INTO session_state(key,value) VALUES('transport.metronome','true')");
    Session s;
    if (!s.load(*store,{},SessionSpec{2,48000,64})) {
        check(false,"load ramp fixture: " + s.error());
        return;
    }
    constexpr auto q = textproj::kPPQ;
    constexpr auto middle = 61907;
    s.transport().locate(middle-1);
    s.transport().play();
    std::array<float,8> left{},right{};
    float* output[]{left.data(),right.data()};
    AudioIo io;
    io.frames=8;io.numOut=2;io.out=output;
    s.process(io);
    check(left[0]==0 && left[1]==0 && left[2]!=0 && left==right,
          "the metronome begins its waveform on the integrated ramp beat");
    s.transport().play(false);
    {
        const auto block = s.beginRender();
        eqi(block.sampleAtTick(2*q),middle,"native clock places the Bezier midpoint");
    }
    auto sample = [&](std::int64_t tick) { return s.beginRender().sampleAtTick(tick); };
    const auto originalQuarter = sample(q);
    const auto originalBefore = sample(q/2);
    const auto originalAfter = sample(3*q) - sample(2*q);
    check(s.setExternalTempoAt(*store,150,q),"apply external tempo inside the ramp");
    eqi(sample(q/2),originalBefore,"external tempo preserves the rendered part before takeover");
    eqi(sample(q),originalQuarter,"external tempo starts on the original takeover sample");
    eqi(sample(2*q)-sample(q),19200,"one performed quarter uses the external BPM");
    check(s.setExternalTempoAt(*store,std::nullopt,2*q),"resume the authored ramp inside its span");
    {
        const auto block = s.beginRender();
        const double fraction = 0.625;
        const double parameter = 1-std::sqrt(1-fraction);
        check(std::abs(block.bpmAtTick(5*q/2)-(90+120*parameter*parameter))<1e-12,
              "authored tempo resumes at its original Bezier phase");
        check(std::abs((block.sampleAtTick(3*q)-block.sampleAtTick(2*q))-originalAfter)<=1,
              "the resumed interval has the same duration at the new physical origin");
    }
    check(store->db().execAndGet("SELECT count(*) FROM tempo_map").getInt()==2 &&
          store->db().execAndGet("SELECT tension FROM tempo_map WHERE pos_ticks=0").getDouble()==1 &&
          OpJournal(*store).count()==0,"performed tempo changes leave the authored map and journal intact");
}

}  // namespace

void testAPlaceholderWakesOnceInstalled() {
    const adi::test::TempDirectory scratch("session", "wakes");
    section("SC-318 -- a missing plug-in wakes once it is installed and a scan has run");
    auto store = makeProject(scratch.path() / "p.adi");
    if (!store) return;

    Loader loader;
    Session s;
    ToneNode tone(0.5f);
    s.setSourcesFor([&](std::int64_t id) {
        return id == 1 ? std::vector<Node*>{&tone} : std::vector<Node*>{};
    });
    SessionSpec spec;
    spec.sampleRate = 48000.0;
    spec.maxFrames = 512;
    check(s.load(*store, loader.fn(), spec), "load: " + s.error());
    check(s.entryFor(101) != nullptr && s.entryFor(101)->placeholder, "Ghost opens as a placeholder");

    // Still not installed: the retry asks, nothing changes, nothing is rebuilt.
    const auto rebuildsBefore = s.stats().rebuilds;
    const int callsBefore = loader.calls;
    eqi(static_cast<long long>(s.retryPlaceholders(*store)), 0, "nothing wakes while it is missing");
    eqi(loader.calls - callsBefore, 1, "the loader was asked for Ghost alone, not the loaded ones");
    eqi(s.stats().rebuilds - rebuildsBefore, 0, "and no graph was rebuilt");
    check(s.entryFor(101) != nullptr && s.entryFor(101)->placeholder, "Ghost is still a placeholder");

    // Installed: the next scan's retry brings it in, in its place, with its stored state.
    loader.ghostInstalled = true;
    eqi(static_cast<long long>(s.retryPlaceholders(*store)), 1, "Ghost wakes");
    const Session::Entry* ge = s.entryFor(101);
    check(ge != nullptr && !ge->placeholder && !ge->retired && ge->trackId == 1,
          "its entry is a loaded device on Keys");
    device::DeviceInstance* ghost = s.instanceFor(101);
    check(ghost != nullptr && ghost->loaded(), "its instance is the plug-in, not a stand-in");
    HalfDevice* woke = loader.made.empty() ? nullptr : loader.made.back();
    check(woke != nullptr && woke == ghost, "the instance the loader made");
    if (woke != nullptr) {
        check(woke->lastState == std::vector<std::uint8_t>{1, 2, 3, 4},
              "the state the placeholder kept reached the plug-in byte for byte");
        check(woke->prepared && woke->lastRate == 48000.0 && woke->lastFrames == 512,
              "prepared at the session's format");
    }
    const std::vector<device::DeviceNode*> keys = s.chainFor(1);
    check(keys.size() == 2 && keys[1] == s.nodeFor(101) && !keys[1]->bypassed(),
          "Keys plays Warm then Ghost, Ghost no longer bypassed");
    eqi(s.stats().placeholders, 0, "no placeholder is counted");
    check(!mentions(s.problems(), "devices#101 (Ghost): kept as a placeholder"),
          "the open's placeholder line is gone");

    Out o(512);
    AudioIo io = makeIo(o, 512);
    s.process(io);
    check(o.first() == 0.125f && o.last() == 0.125f,
          "the tone now passes through Warm AND Ghost (halved twice): got " + std::to_string(o.first()));

    // A later edit keeps the woken instance: refresh finds it compatible, not new.
    const int made = static_cast<int>(loader.made.size());
    check(s.refresh(*store), "refresh: " + s.error());
    check(s.instanceFor(101) == ghost, "a refresh keeps the woken Ghost");
    eqi(static_cast<long long>(loader.made.size()) - made, 0, "and loads nothing again");
    eqi(static_cast<long long>(s.retryPlaceholders(*store)), 0, "a second retry finds nothing to wake");
}

void testADeviceKnowsADIRecords() {
    const adi::test::TempDirectory scratch("session", "records");
    section("SC-333 -- a hosted device is told ADI records, while it plays");
    auto store = makeProject(scratch.path() / "p.adi");
    if (!store) return;
    Loader loader;
    loader.clocked = true;
    Session s;
    ToneNode tone(0.5f); // a sounding input, so the device is not left to doze
    s.setSourcesFor([&](std::int64_t id) {
        return id == 1 ? std::vector<Node*>{&tone} : std::vector<Node*>{};
    });
    SessionSpec spec;
    spec.sampleRate = 48000.0;
    spec.maxFrames = 512;
    check(s.load(*store, loader.fn(), spec), "load: " + s.error());
    HalfDevice* warm = loader.made.empty() ? nullptr : loader.made[0];
    if (warm == nullptr) return;
    Out o(512);
    AudioIo io = makeIo(o, 512);
    s.transport().play();
    s.process(io);
    check(warm->sawPlaying && !warm->sawRecording, "playing: the device is told it plays, not that it records");
    s.setRecordingForDevices(true);
    s.process(io);
    check(warm->sawPlaying && warm->sawRecording, "recording: it is told so");
    s.transport().play(false);
    s.process(io);
    check(!warm->sawPlaying && !warm->sawRecording, "stopped: a recording that has not ended yet does not say it records");
    s.transport().play();
    s.setRecordingForDevices(false);
    s.process(io);
    check(warm->sawPlaying && !warm->sawRecording, "the take ended: playing only");
}

void testLegacyTrackOutputs() {
    const test::TempDirectory scratch{"session", "legacy-audio-to"};
    const auto path = scratch.path() / "original.adi";
    StoreError status{};
    auto song = Store::createEmpty(path, status);
    if (!song) { check(false, "create original song"); return; }
    song->db().exec(
        "INSERT INTO tracks(id,kind,name,monitor_mode) VALUES"
        "(1,'audio','Default',0),(2,'audio','Routed',0),(3,'audio','Bus',0),(9,'master','Main',0);"
        "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db) VALUES"
        "(10,'track',2,'track',3,'main',0),(11,'track',1,'hw_out',2,'main',0);");
    song.reset();
    for (bool readOnly : {true, false}) {
        song = Store::open(path, status, readOnly);
        if (!song) { check(false, "SC-628: reopen original song"); return; }
        check(!hasTrackAudioOutputStorage(*song) &&
              song->db().execAndGet("SELECT count(*) FROM routing").getInt() == 2,
              "SC-628: original routing rows are untouched before 1.31");
        ToneNode direct(0.125f), routed(0.25f);
        Loader loader;
        Session session;
        session.setSourcesFor([&](std::int64_t id) {
            if (id == 1) return std::vector<Node*>{&direct};
            if (id == 2) return std::vector<Node*>{&routed};
            return std::vector<Node*>{};
        });
        if (!session.load(*song, loader.fn(), SessionSpec{2, 48000, 128})) {
            check(false, session.error()); return;
        }
        session.transport().play();
        Out output(128);
        auto io = makeIo(output, 128);
        for (int block = 0; block < 3; ++block) {
            session.process(io);
            io.streamTimeSamples += io.frames;
        }
        check(output.last() == 0.375f, "SC-628: original Main mix includes the default and bus paths, ignoring legacy hw_out");
        session.release();
        song.reset();
    }
}

void testTrackAudioOutputModes() {
    section("SC-277 -- Sends Only and Ext. Out keep the saved routes");
    const test::TempDirectory scratch{"session", "track-output-modes"};
    StoreError status{};
    auto store = Store::createEmpty(scratch.path() / "song.adi", status);
    check(store != nullptr, "create staged output-mode fixture");
    if (!store) return;
    store->db().exec(
        "INSERT INTO tracks(id,kind,name,monitor_mode) VALUES"
        "(1,'audio','Source',0),(3,'audio','Receiver',0),(4,'return','Return',0),"
        "(5,'midi','External Synth',1),(9,'master','Main',0);"
        "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db) VALUES"
        "(10,'track',1,'track',3,'main',0),(11,'track',1,'track',4,'send',0);");
    OpRequest hardware;
    hardware.opType = "routing.connect";
    hardware.payload = {{"id", 12}, {"srcKind", "track"}, {"src", 5}, {"dstKind", "hw_out"}, {"dst", 0},
                        {"kind", "main"}, {"midiPort", "out:fixture"}, {"midiChannel", 7}};
    OpJournal journal(*store);
    if (!journal.commit(hardware).ok) {
        check(false, "save the independent hardware MIDI route");
        return;
    }

    using rows::TrackAudioOutputMode;
    const std::array<std::int64_t, 2> externalSources{1, 5};
    const std::array<std::int64_t, 1> audioSource{1};
    check(!hasTrackAudioOutputStorage(*store) &&
              !prepareTrackAudioOutputMode(*store, audioSource, TrackAudioOutputMode::ExtOut, "ext:stereo:3").ok &&
              prepareTrackAudioOutputMode(*store, audioSource, TrackAudioOutputMode::Normal).ok,
          "projects without the staged table keep Normal audio routing");
    std::ifstream schema(ADI_TRACK_ROUTING_SCHEMA, std::ios::binary);
    check(static_cast<bool>(schema), "open staged output mode schema");
    if (!schema) return;
    store->db().exec(std::string{std::istreambuf_iterator<char>(schema), std::istreambuf_iterator<char>()});
    const auto external = prepareTrackAudioOutputMode(*store, externalSources, TrackAudioOutputMode::ExtOut, "ext:stereo:3");
    const bool suppressed = external.ok && journal.commit(external.requests).ok;
    check(suppressed, "save Ext. Out before loading the Session");
    if (!suppressed) return;
    eqi(store->db().execAndGet("SELECT count(*) FROM routing").getInt(), 3,
        "Ext. Out preserves all three stored audio and MIDI routes");

    ToneNode tone(0.25f);
    Loader loader;
    Session session;
    session.setSourcesFor([&](std::int64_t id) {
        return id == 1 ? std::vector<Node*>{&tone} : std::vector<Node*>{};
    });
    if (!session.load(*store, loader.fn(), SessionSpec{2, 48000, 128})) {
        check(false, session.error());
        return;
    }
    session.transport().play();
    Out output(128);
    auto io = makeIo(output, 128);
    std::uint32_t note = 0;
    MidiHardwareSink sink{&note, [](void* context, std::uint64_t port, std::int64_t track, std::int64_t,
                                  std::uint32_t word) noexcept {
        if (port == midiPortKey("out:fixture") && track == 5 && (word & 0xfff00000u) == 0x20900000u)
            *static_cast<std::uint32_t*>(context) = word;
    }};
    io.midiHardware = &sink;
    const auto render = [&](float expected, const char* message) {
        for (int block = 0; block < 3; ++block) {
            session.process(io);
            io.streamTimeSamples += io.frames;
        }
        check(output.last() == expected, message);
    };
    check(session.enqueueMidiInput(2, {0, EventType::NoteOn, 0, 60, 1, 0, 1.0}), "queue a routed live MIDI note");
    render(0.25f, "Ext. Out leaves only the return on Main");
    check(note == 0x20963c7fu, "Ext. Out does not change the selected MIDI hardware endpoint or channel");

    std::string reason;
    const auto apply = [&](TrackAudioOutputMode mode) {
        const auto edit = prepareTrackAudioOutputMode(*store, audioSource, mode);
        return edit.ok && session.validateRouting(edit.candidate, reason) &&
               journal.commit(edit.requests).ok && session.refresh(*store);
    };
    check(apply(TrackAudioOutputMode::SendsOnly), "restore and preflight the send absent in the original graph");
    render(0.25f, "Sends Only plays the return");
    check(apply(TrackAudioOutputMode::Normal), "restore the previous main route");
    eqi(store->db().execAndGet("SELECT count(*) FROM routing WHERE id=10 AND dst_id=3").getInt(), 1,
        "Normal preserves the main route's identity");
    render(0.5f, "Normal plays the main path and the return");
    History history(*store);
    check(history.undo().ok && session.refresh(*store), "undo restoring the main path");
    render(0.25f, "Undo restores Sends Only");
    check(history.undo().ok && session.refresh(*store), "undo restoring the send path");
    render(0.25f, "the next Undo restores Ext. Out");
    check(history.redo().ok && session.refresh(*store), "redo restoring the send path");
    render(0.25f, "Redo restores Sends Only");

    const auto monitor = [&](bool on) {
        store->db().exec(on ? "UPDATE tracks SET monitor_mode=1 WHERE id=3"
                            : "UPDATE tracks SET monitor_mode=0 WHERE id=3");
        return session.refresh(*store);
    };
    check(journal.commit(setTrackAudioInput(3, rows::TrackAudioInput{1, Tap::PostFx})).ok && monitor(true),
          "SC-277: Monitor In taps a source track without hardware inputs");
    render(0.5f, "Monitor In hears both the source return and the receiver's independent tap");
    check(monitor(false), "switch the receiver to Monitor Off");
    render(0.25f, "Monitor Off does not copy the source into playback");
    auto loop = rows::readModel(*store);
    const auto source = std::ranges::find(loop.tracks, 1, &rows::Track::id);
    if (source != loop.tracks.end()) source->audioInput = rows::TrackAudioInput{3, Tap::PostMixer};
    check(source != loop.tracks.end() && !session.validateRouting(loop, reason),
          "staged Audio From preflight refuses a feedback loop");
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("adi_session_tests -- a project, live (ADR-0122)\n\n");
    testAProjectLoadsAndPlays();
    testBlockSizeChangesWithoutReload();
    testRateChangeKeepsThePlace();
    testRefreshFollowsTheRows();
    testStateAndTheMirror();
    testAProjectWithoutAMasterIsRefusedNotCrashed();
    testNothingLoadedIsSilence();
    testTheExpressionRoute();
    testARouteADeviceCannotTake();
    testAPlaceholderWakesOnceInstalled();
    testADeviceKnowsADIRecords();
    testTempoRampTransport();
    testLegacyTrackOutputs();
    testTrackAudioOutputModes();
    std::printf("\n%s -- %d checks, %d failure(s)\n",
                g_failures ? "FAILED" : "PASS", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
