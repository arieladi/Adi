// SPDX-License-Identifier: GPL-3.0-or-later
//
// The round-trip corpus. ADR-0021 §7.4.
//
// This is the test the whole op design exists to pass:
//
//     Apply an op log to an empty project twice, under deliberately different
//     UI state, and the two projects must be identical.
//
// It is what separates a log that is REPLAYABLE from one that is merely
// undoable, and replayability is what makes the log a real account of the
// project rather than a convenience for Ctrl-Z. An op that reads ambient state
// (ADR-0021 §7.2) fails here and nowhere else: it will look fine in every unit
// test, because a unit test does not vary the ambience.
//
// The oracle is `digestProject`, which deliberately EXCLUDES the UI tables. That
// exclusion is what makes a match meaningful — the two projects have different
// UI state by construction, so matching proves the ops did not consume it.

#include "temp_directory.hpp"

#include "adi/digest.hpp"
#include "adi/blob.hpp"
#include "adi/history.hpp"
#include "adi/media/blake3.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <string>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace adi;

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

struct Scratch {
    adi::test::TempDirectory temp; // destroyed after store/file members
    fs::path dir;
    explicit Scratch(const char* n)
        : temp("replay", n), dir(temp.path()) {
    }
    fs::path operator/(const char* l) const { return dir / l; }
};

/// The `state_blobs` row `device.loadState` references.
///
/// CONTENT, not an op, and seeded into every store this file makes rather than
/// applied through the log. That distinction is ADR-0038: opaque plugin state
/// is addressed by hash and travels with the file exactly as media does
/// (ADR-0032), so an op carries the hash and never the bytes. An op that
/// inlined them would put a sampler's embedded content into the undo log once
/// per tweak, and the undo log would become the largest thing in the project.
///
/// The hash is a LITERAL because ADR-0021 says an op never derives a value it
/// was not handed: the host digests the bytes when it reads them out of the
/// plugin, and the op carries the result.
constexpr const char* kCorpusBlobHash = "b3f00dcafe0000000000000000000000";

void seedStateBlob(Store& s) {
    SQLite::Statement st(s.db(),
        "INSERT OR IGNORE INTO state_blobs(hash_blake3, data, size_bytes) "
        "VALUES (?, ?, ?)");
    st.bind(1, kCorpusBlobHash);
    const std::string bytes = "opaque-vst3-chunk";
    st.bind(2, bytes.data(), static_cast<int>(bytes.size()));
    st.bind(3, static_cast<std::int64_t>(bytes.size()));
    st.exec();
}

/// Every store here is born with the blob already in it -- including the one
/// the reopen test replays the log's second half into, which is a store the
/// corpus runner never touches.
std::unique_ptr<Store> blank(const fs::path& p) {
    StoreError e = StoreError::Ok;
    auto s = Store::createEmpty(p, e);
    if (s) seedStateBlob(*s);
    return s;
}

// --- the corpus ---------------------------------------------------------------
//
// One scripted session, exercising every op that has a handler and all three
// inverse shapes. Every value is a literal: no op here reads anything it was not
// handed, which is the property under test.

std::vector<OpRequest> corpus() {
    std::vector<OpRequest> v;

    auto op = [&](const char* type, Payload p, const char* label,
                  Actor a = Actor::User, const char* detail = "") {
        OpRequest r;
        r.opType = type;
        r.payload = std::move(p);
        r.label = label;
        r.actor = a;
        r.actorDetail = detail;
        v.push_back(std::move(r));
    };

    op("project.setName", {{"name", "Round Trip"}}, "Name the project");
    op("track.create", {{"id", 10}, {"kind", "midi"}, {"name", "Keys"}}, "Add Keys");
    op("track.create", {{"id", 11}, {"kind", "audio"}, {"name", "Vox"}}, "Add Vox");
    op("track.create", {{"id", 12}, {"kind", "group"}, {"name", "Bus"}}, "Add Bus");
    op("track.setFreeze", {{"id",11},{"before",{{"armed",0},{"frozen",0},{"media",nullptr},{"render",nullptr}}},
        {"after",{{"armed",0},{"frozen",0},{"media",nullptr},{"render",nullptr}}}}, "Captured unfrozen state");
    // Ids are caller-allocated and deliberately NOT sequential, so a handler
    // that quietly used rowid order instead would diverge.
    op("track.create", {{"id", 7}, {"kind", "midi"}, {"name", "Drums"},
                        {"parent", 12}, {"index", 3}}, "Add Drums under Bus");
    Payload binding={{"device_name","Keys"},{"protocol","midi"},{"channel",1},
        {"msg_type","cc"},{"msg_num",7},{"osc_path",nullptr},{"target_kind","track"},
        {"target_id",10},{"target_param","volume"},{"mode",0},{"takeover",1},
        {"range_min",0.0},{"range_max",1.0},{"enabled",true}};
    op("controller.bind", {{"id",81},{"binding",binding}}, "Learn volume");
    binding["target_param"]="pan";
    op("controller.bind", {{"id",81},{"binding",binding}}, "Relearn pan");
    op("controller.unbind", {{"id",81}}, "Unlearn pan");
    op("controller.bind", {{"id",82},{"binding",binding}}, "Keep project binding");
    op("track.setRecordQuantize", {{"id",10},{"on",false},{"grid","1/8"}}, "Free record");
    op("track.setPlayQuantize", {{"id",10},{"on",true},{"grid","1/16"},{"forgivenessMs",30.0}}, "Live quantize");
    op("track.setKeepMonitoringLatency", {{"id",10},{"on",false}}, "Remove monitoring latency");
    op("track.restoreRecording", {{"id",10}}, "Remove captured recording overrides");
    op("track.setRecordQuantize", {{"id",10},{"on",true},{"grid","1/32"}}, "Record thirty-seconds");
    op("track.rename", {{"id", 11}, {"name", "Lead Vocal"}}, "Rename Vox");
    op("track.setMute", {{"id", 7}, {"muted", true}}, "Mute Drums");
    op("track.setMute", {{"id", 10}, {"muted", false}}, "Unmute Keys");
    // An agent-authored edit, so attribution is exercised too.
    op("track.rename", {{"id", 10}, {"name", "Rhodes"}}, "Agent renames Keys",
       Actor::Agent, "adi-agent/claude-opus-5");
    op("track.delete", {{"id", 11}}, "Delete Lead Vocal");

    // The catalogue widened to 50 ops; every new handler has to be free of
    // ambient state, and this is the only test that can tell. So the corpus
    // covers one of each shape rather than staying at the original six.
    op("mixer.setVolume", {{"id", 10}, {"db", -3.25}}, "Trim Rhodes");
    op("mixer.setPan", {{"id", 10}, {"pan", -0.5}}, "Pan Rhodes left");
    op("track.setSolo", {{"id", 7}, {"soloed", true}}, "Solo Drums");
    op("track.setInput", {{"id", 7}, {"input", "in:1"}}, "Route Drums input");
    op("track.reorder", {{"id", 7}, {"index", 0}}, "Move Drums first");
    op("project.insertTempoEvent", {{"pos", 0}, {"bpm", 128.0}}, "Set tempo");
    op("project.insertTempoEvent", {{"pos", 46126080}, {"bpm", 140.0}}, "Tempo up");
    op("project.insertTimeSignature", {{"pos", 0}, {"num", 7}, {"den", 8}}, "7/8");
    op("routing.connect", {{"id", 1}, {"srcKind", "track"}, {"src", 7},
                           {"dstKind", "track"}, {"dst", 12}, {"kind", "main"}},
       "Drums into Bus");
    op("routing.setGain", {{"id", 1}, {"db", -2.0}}, "Trim the send");

    // Clips and notes -- the blob path, which nothing else in this corpus
    // reaches. A note edit is a read-modify-write of one clip's blob, so an
    // ambient-state bug there would corrupt musical content rather than a flag.
    op("clip.create", {{"id", 40}, {"track", 10}, {"kind", "midi"},
                       {"name", "Riff"}, {"pos", 0}, {"length", 23063040}},
       "Add a clip");
    op("note.insert", {{"clip", 40}, {"note", 1}, {"start", 0},
                       {"dur", 1441440}, {"key", 60}, {"vel", 96}}, "C");
    op("note.insert", {{"clip", 40}, {"note", 2}, {"start", 1441440},
                       {"dur", 1441440}, {"key", 64}, {"vel", 88}}, "E");
    op("note.insert", {{"clip", 40}, {"note", 3}, {"start", 2882880},
                       {"dur", 2882880}, {"key", 67}, {"vel", 72}}, "G");
    op("note.setVelocity", {{"clip", 40}, {"note", 2}, {"vel", 110}}, "Accent E");
    op("note.move", {{"clip", 40}, {"note", 3}, {"start", 4324320}, {"key", 69}},
       "Move G to A");
    op("note.delete", {{"clip", 40}, {"note", 1}}, "Drop the C");
    op("clip.resize", {{"id", 40}, {"pos", 1441440}, {"length", 11531520}}, "Trim");

    // Literal note.applyDiff creation is replayed under both ambient states.
    // The producer supplies the stream identity and complete native row, so
    // neither application chooses an ID or evaluates a default.
    op("clip.create", {{"id", 41}, {"track", 10}, {"kind", "midi"},
                       {"name", "Captured notes"}, {"pos", 0}, {"length", 23063040}},
       "Add diff clip");
    NoteRecord diffNote{};
    diffNote.note_id = std::uint64_t{0x8000000000000011ULL};
    diffNote.start_ticks = -120;
    diffNote.dur_ticks = 1441440;
    diffNote.key = 65;
    diffNote.vel_on = 91;
    diffNote.vel_off = 37;
    diffNote.channel = 2;
    diffNote.flags = static_cast<std::uint16_t>(NoteFlags::Muted | NoteFlags::Selected);
    diffNote.probability = 8750;
    diffNote.tuning_cents = 3.25f;
    std::vector<std::uint8_t> noteBytes(sizeof diffNote);
    std::memcpy(noteBytes.data(), &diffNote, sizeof diffNote);
    const auto emptyNotes = writeStream<NoteRecord>(FourCC::Notes, {});
    std::vector<std::uint8_t> emptyBytes(emptyNotes.size());
    std::memcpy(emptyBytes.data(), emptyNotes.data(), emptyNotes.size());
    const Payload create = {{"id", 700}, {"clip_id", 41}, {"stream_kind", "notes"},
                            {"channel", nullptr}, {"controller", nullptr},
                            {"data", Payload::binary(std::move(emptyBytes))}};
    op("note.applyDiff", {{"clip", 41}, {"stream_id", 700}, {"from", "absent"},
        {"added", Payload::array({Payload{{"bytes", Payload::binary(std::move(noteBytes))}}})},
        {"removed", Payload::array()}, {"changed", Payload::array()}, {"create", create}},
       "Add captured note");

    // MI-02 carries both literal intent and its complete induced effects. This
    // corpus supplies them independently, with no capture/selection/producer
    // call during replay. Even the inactive victim collides by stored key.
    const auto packetFor = [](const NoteRecord& note) {
        std::vector<std::uint8_t> bytes(sizeof note);
        std::memcpy(bytes.data(), &note, sizeof note);
        return Payload{{"bytes", Payload::binary(std::move(bytes))}};
    };
    const std::array<NoteRecord, 1> priorNotes{{diffNote}};
    const auto priorBytes = writeStream<NoteRecord>(FourCC::Notes, priorNotes);
    const auto priorHash = media::blake3Bytes(priorBytes);
    if (!priorHash) throw std::runtime_error("cannot hash literal overlap corpus baseline");
    NoteRecord incoming{};
    incoming.note_id = std::uint64_t{0x8000000000000012ULL};
    incoming.start_ticks = 720600;
    incoming.dur_ticks = 1000;
    incoming.key = 65;
    incoming.vel_on = 100;
    incoming.vel_off = 64;
    incoming.channel = 7;
    incoming.probability = 10000;
    incoming.tuning_cents = -3.25f;
    auto shortened = diffNote;
    shortened.dur_ticks = 720720;
    const auto incomingPacket = packetFor(incoming);
    const Payload overlapIntent = {{"added", Payload::array({incomingPacket})},
        {"removed", Payload::array()}, {"changed", Payload::array()}};
    op("note.applyDiff", {{"clip", 41}, {"stream_id", 700}, {"from", priorHash.hex},
        {"added", Payload::array({incomingPacket})}, {"removed", Payload::array()},
        {"changed", Payload::array({Payload{{"old", packetFor(diffNote)}, {"new", packetFor(shortened)}}})},
        {"overlap", {{"version", 1}, {"intent", overlapIntent},
            {"expression_guards", Payload::array({Payload{{"note_id", diffNote.note_id}, {"rows", Payload::array()}}})}}}},
       "Shorten the overlapping note");

    // Devices (OPS.md 9.7). The chain first, because device.chain_id is NOT
    // NULL with foreign keys on, and then the whole device lifecycle: insert,
    // parameters, opaque state, preset, move, and the scalars.
    //
    // The state blob these reference is seeded identically into both stores
    // before the corpus runs. That is not a shortcut: `state_blobs` is
    // CONTENT, addressed by hash and travelling with the file, exactly as
    // media does (ADR-0032, ADR-0038). An op that inlined the bytes would put
    // a sampler's embedded content into the undo log twice.
    const Payload builtinRow={{"id",400},{"format","internal"},{"uid","org.adidaw.builtin.utility"},
        {"vendor","ADI"},{"name","Utility"},{"version","2"},{"subtype","effect"},
        {"path_hint",""},{"is_shell",0},{"shell_id",nullptr}};
    op("pluginRef.register", {{"id",400},{"row",builtinRow}}, "Register Utility");
    op("pluginRef.unregister", {{"id",400}}, "Forget unused Utility reference");
    op("pluginRef.register", {{"id",400},{"row",builtinRow}}, "Register Utility again");
    op("chain.create", {{"id", 60}, {"track", 10}, {"name", "Rhodes FX"}},
       "A chain on Rhodes");
    op("device.insert", {{"id", 70}, {"chain", 60}, {"ord", 0},
                         {"name", "Compressor"},{"ref",400}}, "Insert a compressor");
    op("device.insert", {{"id", 71}, {"chain", 60}, {"ord", 1},
                         {"name", "Reverb"}, {"always", true}}, "Insert a reverb");
    // ADR-0011: a device whose plugin did not load is STILL INSERTED. Undoing
    // a removal must restore a placeholder, not a device claiming to have
    // loaded, so `missing` travels in the payload.
    op("device.insert", {{"id", 72}, {"chain", 60}, {"ord", 2},
                         {"name", "Valhalla VintageVerb"}, {"missing", true}},
       "A device whose plugin is absent");

    op("device.setParam", {{"dev", 70}, {"param", "threshold"},
                           {"norm", 0.25}, {"real", -18.0}, {"display", "-18.0 dB"}},
       "Threshold");
    // No real value: the VST3 case, where the API gives a display string and
    // nothing parseable (ADR-0057). `real` stays NULL rather than becoming 0.
    op("device.setParam", {{"dev", 70}, {"param", "ratio"}, {"norm", 0.5}},
       "Ratio, normalized only");
    op("device.setParam", {{"dev", 70}, {"param", "threshold"},
                           {"norm", 0.4}, {"real", -12.0}, {"display", "-12.0 dB"}},
       "Move the threshold again");
    // Absence: setting `norm` to null REMOVES the stored row, which is what
    // the inverse of a first-ever touch has to do.
    op("device.setParam", {{"dev", 70}, {"param", "ratio"}, {"norm", nullptr}},
       "Untouch the ratio");

    op("device.loadState", {{"dev", 70}, {"role", "component"},
                            {"hash", kCorpusBlobHash}, {"hint", "vst3"}},
       "Component state");
    op("device.loadState", {{"dev", 70}, {"role", "controller"},
                            {"hash", kCorpusBlobHash}}, "Controller state");
    op("device.setPreset", {{"dev", 70}, {"preset", "Vocal Bus"}}, "Name the preset");
    // ADR-0149: a route set, changed, and one that leaves with its device.
    op("device.setExpressionRoute", {{"dev", 70}, {"route", "mpe_midi"}}, "MPE over MIDI");
    op("device.setExpressionRoute", {{"dev", 70}, {"route", nullptr}}, "Back to Auto");
    op("device.setExpressionRoute", {{"dev", 72}, {"route", "plain"}}, "Plain on the missing one");
    // ADR-0154: a panel configured, reordered, and one that leaves with its device.
    op("device.setPanel", {{"dev", 70}, {"params", {"ratio", "attack"}}}, "Configure the panel");
    op("device.setPanel", {{"dev", 70}, {"params", {"attack", "ratio"}}}, "Reorder it");
    op("device.setPanel", {{"dev", 72}, {"params", nlohmann::json::array()}}, "Empty the missing one's");
    op("device.setEnabled", {{"id", 71}, {"enabled", false}}, "Bypass the reverb");
    op("device.rename", {{"id", 71}, {"name", "Plate"}}, "Rename it");
    op("device.setLatency", {{"id", 70}, {"latency", 2048}}, "Report lookahead");
    op("device.move", {{"id", 71}, {"chain", 60}, {"ord", 0}}, "Reverb first");
    op("device.remove", {{"id", 72}}, "Remove the missing device");

    // Ephemeral, interleaved: they must not disturb the project OR the digest.
    op("transport.seek", {{"pos", 5765760}}, "Locate", Actor::User);
    op("transport.play", Payload::object(), "Play");
    op("transport.stop", Payload::object(), "Stop");

    op("project.setName", {{"name", "Round Trip Final"}}, "Rename the project");
    return v;
}

/// Applies the corpus one transaction at a time, so undo has several steps to
/// walk rather than one big one.
bool applyCorpus(Store& s) {
    OpJournal j(s);
    for (const auto& r : corpus()) {
        const auto res = j.commit(r);
        if (!res.ok) {
            std::printf("  (corpus op %s failed: %s)\n", r.opType.c_str(), res.error.c_str());
            return false;
        }
    }
    return true;
}

/// Ambient state that MUST NOT reach an op. Set differently in each project.
void setAmbience(Store& s, int variant) {
    {
        auto& db = s.db();
        SQLite::Statement st(db, "INSERT INTO session_state(key, value) VALUES (?,?)");
        const auto put = [&](const char* k, const std::string& v) {
            st.reset();
            st.bind(1, k);
            st.bind(2, v);
            st.exec();
        };
        if (variant == 0) {
            put("selection", "clip:1,clip:2,track:10");
            put("playhead_ticks", "0");
            put("grid_ticks", "1441440");
            put("zoom_x", "1.0");
        } else {
            put("selection", "track:7");
            put("playhead_ticks", "99532800");
            put("grid_ticks", "720720");
            put("zoom_x", "4.75");
        }
    }
    // The transport's step-free controls too (the declared-reads inventory's
    // W2): the loop, the metronome and its options, count-in, punch and the
    // song start, each set by its own operation and different in each project.
    // No undoable operation may read them (ADR-0269 d10). The corpus has no
    // time edits. Replay against a different legacy loop row has its own
    // pending probe in test_undo_declared_reads.cpp.
    const bool on = variant != 0;
    const std::int64_t bar = 5765760;
    const std::array<std::pair<const char*, Payload>, 6> controls{{
        {"transport.setLoop", Payload{{"on", on}, {"start", on ? 4 * bar : bar}, {"end", on ? 6 * bar : 2 * bar}}},
        {"transport.setMetronome", Payload{{"on", on}}},
        {"transport.setMetronomeOptions", Payload{{"eighthNotes", on}}},
        {"transport.setCountIn", Payload{{"bars", on ? 2 : 1}}},
        {"transport.setPunch", Payload{{"in", on}, {"out", !on}}},
        {"transport.setSongStart", Payload{{"on", on}, {"start", on ? 3 * bar : 0}}},
    }};
    for (const auto& [type, payload] : controls) {
        OpRequest r;
        r.opType = type;
        r.payload = payload;
        const auto res = OpJournal(s).commit(r);
        if (!res.ok) throw std::runtime_error(std::string("ambient ") + type + ": " + res.error);
    }
}

// --- the tests -----------------------------------------------------------------

void testReplayUnderDifferentAmbience() {
    section("ADR-0021: the same log, twice, under different UI state");
    Scratch sc("replay");

    auto a = blank(sc / "a.adi");
    auto b = blank(sc / "b.adi");
    check(a && b, "two blank projects");
    if (!a || !b) return;

    // Different selection, playhead, grid and zoom in each. If any op reads
    // ambient state, this is where it shows.
    setAmbience(*a, 0);
    setAmbience(*b, 1);

    check(applyCorpus(*a), "corpus applied to A");
    check(applyCorpus(*b), "corpus applied to B");

    check(b->db().execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.builtin.utility' "
                             "AND key='parameter_version' AND criticality='essential'").getInt() == 1,
          "replaying Utility registration restores its essential marker");

    const auto da = digestProject(*a);
    const auto db_ = digestProject(*b);

    check(da.tableCount > 25, "the digest covers the project tier, saw " +
                                  std::to_string(da.tableCount) + " tables");
    check(da.rowCount > 0, "and some rows, saw " + std::to_string(da.rowCount));
    check(da.text == db_.text,
          "the two projects are IDENTICAL despite different UI state\n"
          "        A " + da.fingerprint + "  B " + db_.fingerprint);

    if (da.text != db_.text) {
        // A diff is worth far more than a hash mismatch when this ever fires.
        std::vector<std::string> la, lb;
        auto split = [](const std::string& s, std::vector<std::string>& out) {
            std::string cur;
            for (char c : s) { if (c == '\n') { out.push_back(cur); cur.clear(); } else cur += c; }
        };
        split(da.text, la);
        split(db_.text, lb);
        for (std::size_t i = 0; i < std::max(la.size(), lb.size()) && i < 400; ++i) {
            const std::string x = i < la.size() ? la[i] : "<none>";
            const std::string y = i < lb.size() ? lb[i] : "<none>";
            if (x != y) std::printf("        A: %s\n        B: %s\n", x.c_str(), y.c_str());
        }
    }

    // And the ambience really was different -- otherwise the test proves nothing.
    const auto sa = a->db().execAndGet(
        "SELECT value FROM session_state WHERE key='selection'").getString();
    const auto sb = b->db().execAndGet(
        "SELECT value FROM session_state WHERE key='selection'").getString();
    check(sa != sb, "the two projects really did have different selections");
}

void testDigestIgnoresRowidOrder() {
    section("the oracle itself: content order, not storage order");
    Scratch sc("order");
    auto a = blank(sc / "a.adi");
    auto b = blank(sc / "b.adi");
    if (!a || !b) return;

    OpJournal ja(*a), jb(*b);
    const char* names[] = {"Alpha", "Beta", "Gamma"};
    const std::int64_t ids[] = {30, 20, 10};

    // A inserts ascending, B descending. Same set, different rowid assignment.
    for (int i = 0; i < 3; ++i) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", ids[i]}, {"kind", "midi"}, {"name", names[i]}};
        ja.commit(r);
    }
    for (int i = 2; i >= 0; --i) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", ids[i]}, {"kind", "midi"}, {"name", names[i]}};
        jb.commit(r);
    }

    check(digestProject(*a).text == digestProject(*b).text,
          "insertion order does not change the digest");

    // And the oracle is not just always-equal: a real difference must show.
    OpRequest extra;
    extra.opType = "track.rename";
    extra.payload = {{"id", 10}, {"name", "Different"}};
    jb.commit(extra);
    check(digestProject(*a).text != digestProject(*b).text,
          "but a genuine difference DOES change it -- the oracle discriminates");
}

void testDigestExclusions() {
    section("the oracle excludes exactly what it should");
    Scratch sc("excl");
    auto s = blank(sc / "p.adi");
    if (!s) return;
    const auto tables = digestedTables(*s);
    const auto has = [&](const char* t) {
        return std::find(tables.begin(), tables.end(), t) != tables.end();
    };
    check(!has("ops"), "the log is excluded -- replay makes new seqs and timestamps");
    check(!has("op_branches"), "and so are the branch heads");
    check(!has("session_state"), "UI state is excluded -- the replay test VARIES it");
    check(!has("ui_view") && !has("window_state"), "as are the other UI tables");
    check(!has("adi_meta") && !has("session_lock"), "and the volatile metadata");

    check(has("tracks") && has("clips") && has("routing"), "but the music is included");
    check(has("event_streams") && has("note_expression"), "including the blobs");
    check(has("media_files"), "and the media pool");
}

void testUndoAllRestoresTheEmptyProject() {
    section("undo everything == never did anything");
    Scratch sc("undoall");
    auto s = blank(sc / "p.adi");
    if (!s) return;

    const auto empty = digestProject(*s);
    check(applyCorpus(*s), "corpus applied");
    const auto full = digestProject(*s);
    check(empty.text != full.text, "the corpus changed the project");

    History h(*s);
    int steps = 0;
    while (h.canUndo() && steps < 100) {
        const auto r = h.undo();
        if (!r.ok) { check(false, "undo failed: " + r.error); break; }
        ++steps;
    }
    // Not corpus().size(): the ephemeral transport ops create no undo steps,
    // which is OPS.md §10 holding inside the corpus rather than only in a unit
    // test. Count what should actually be undoable.
    int undoable = 0;
    for (const auto& r : corpus()) {
        const auto* d = OpRegistry::instance().find(r.opType);
        if (d && !d->ephemeral) ++undoable;
    }
    check(undoable < static_cast<int>(corpus().size()),
          "the corpus really does contain ephemeral ops to skip");
    check(steps == undoable,
          "undid every undoable transaction: " + std::to_string(steps) + " of " +
              std::to_string(corpus().size()) + " ops, " +
              std::to_string(static_cast<int>(corpus().size()) - undoable) + " ephemeral");
    check(digestProject(*s).text == empty.text,
          "the project is byte-identical to the one that never had anything done to it");
}

void testUndoAllRedoAllIsIdentity() {
    section("undo everything then redo everything == identity");
    Scratch sc("undoredo");
    auto s = blank(sc / "p.adi");
    if (!s) return;

    check(applyCorpus(*s), "corpus applied");
    const auto before = digestProject(*s);

    History h(*s);
    int undone = 0;
    while (h.canUndo() && undone < 100) { h.undo(); ++undone; }
    int redone = 0;
    while (h.canRedo() && redone < 100) { h.redo(); ++redone; }

    check(undone == redone, "redid as many steps as were undone (" +
                                std::to_string(undone) + "/" + std::to_string(redone) + ")");
    check(digestProject(*s).text == before.text,
          "and the project came back byte-identical -- inverses really do invert");
}

void testReplayAcrossAClose() {
    section("replay survives a close and reopen");
    Scratch sc("persist");
    const auto pa = sc / "a.adi";
    const auto pb = sc / "b.adi";

    {
        auto a = blank(pa);
        if (!a) return;
        check(applyCorpus(*a), "corpus applied to A");
        check(a->close(), "A closed cleanly");
    }
    {
        // B does the same work but in two sessions, closing in between -- a
        // WAL checkpoint boundary in the middle of the log.
        auto b = blank(pb);
        if (!b) return;
        OpJournal j(*b);
        const auto ops = corpus();
        for (std::size_t i = 0; i < ops.size() / 2; ++i) j.commit(ops[i]);
        check(b->close(), "B closed mid-corpus");
    }
    {
        StoreError e = StoreError::Ok;
        auto b = Store::open(pb, e);
        check(b != nullptr, "B reopened");
        if (!b) return;
        OpJournal j(*b);
        const auto ops = corpus();
        for (std::size_t i = ops.size() / 2; i < ops.size(); ++i) {
            const auto r = j.commit(ops[i]);
            check(r.ok, "second half op " + ops[i].opType + ": " + r.error);
        }
        check(b->close(), "B closed again");
    }

    StoreError e = StoreError::Ok;
    auto a = Store::open(pa, e, true);
    auto b = Store::open(pb, e, true);
    check(a && b, "both reopened for comparison");
    if (!a || !b) return;
    check(digestProject(*a).text == digestProject(*b).text,
          "a log applied in one session and in two produce identical projects");
}

void testAgentAndUserProduceTheSameProject() {
    section("who ran the op does not change what it did");
    Scratch sc("actor");
    auto a = blank(sc / "a.adi");
    auto b = blank(sc / "b.adi");
    if (!a || !b) return;

    OpJournal ja(*a), jb(*b);
    for (int i = 0; i < 2; ++i) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", 1}, {"kind", "midi"}, {"name", "T"}};
        r.actor = i ? Actor::Agent : Actor::User;
        r.actorDetail = i ? "adi-agent/claude-opus-5" : "";
        (i ? jb : ja).commit(r);
    }
    check(digestProject(*a).text == digestProject(*b).text,
          "an agent's edit and a user's edit leave the project in the same state");
    // Attribution still differs -- in the log, which the digest excludes.
    const auto agentOps = b->db()
        .execAndGet("SELECT COUNT(*) FROM ops WHERE actor='agent'").getInt();
    check(agentOps == 1, "while the log still records who did it");
}

}  // namespace

int runAll() {
    std::printf("adi_replay_tests -- ADR-0021 7.4, the round-trip corpus\n\n");
    testDigestExclusions();
    testDigestIgnoresRowidOrder();
    testReplayUnderDifferentAmbience();
    testUndoAllRestoresTheEmptyProject();
    testUndoAllRedoAllIsIdentity();
    testReplayAcrossAClose();
    testAgentAndUserProduceTheSameProject();
    std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks,
                g_failures);
    return g_failures ? 1 : 0;
}

int main() {
    // Unbuffered, so the last line before a crash survives. On Windows a
    // crashing test binary loses its whole block-buffered stdout, and the
    // harness then prints a blank line where a failure should be -- which is
    // how adi_device_tests' 383 KB overrun looked like a harness glitch for
    // two runs before anyone ran the binary directly.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // OpRegistry::instance() throws if the catalogue is malformed (OPS.md 3).
    // Uncaught, that is abort() -- on Windows a modal dialog that blocks the
    // run rather than reporting it. Catch it and say what is wrong.
    try {
        return runAll();
    } catch (const std::exception& e) {
        std::printf("\nFAILED -- exception escaped: %s\n", e.what());
        return 1;
    }
}
