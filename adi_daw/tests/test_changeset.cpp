// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Propose-tier changeset: ADR-0145 d9, AI-AGENT §6, ADR-0148.
//
// What must hold, and what each section proves:
//   * a preview runs the ops and leaves the file exactly as it was;
//   * the diff shows what Apply will do, in text and as before/after values;
//   * Apply is one transaction, one undo step, actor agent, and its
//     agent_requests row lives or dies with the ops;
//   * a changeset built on a head that moved is refused as stale;
//   * the guardrails refuse what the agent may not emit, and the op cap holds.

#include "temp_directory.hpp"

#include "adi/automation_lanes.hpp"
#include "adi/changeset.hpp"
#include "adi/clip_commands.hpp"
#include "adi/clip_property_ops.hpp"
#include "adi/digest.hpp"
#include "adi/edit_rows.hpp"
#include "adi/history.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/textproj_store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace adi;
using namespace adi::agent;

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

constexpr std::int64_t kT0 = 1790253296000000;

struct Fixture {
    adi::test::TempDirectory temp;   // destroyed after the store
    fs::path path;
    std::unique_ptr<Store> store;
    explicit Fixture(const char* n) : temp("changeset", n), path(temp.path() / "p.adi") {
        StoreError e = StoreError::Ok;
        store = Store::createEmpty(path, e);
        if (!store) return;
        store->db().exec("INSERT INTO project(id,name) VALUES (1,'Song')");
        OpJournal j(*store);
        for (const auto& [id, name] : {std::pair<int, const char*>{1, "Keys"}, {2, "Bass"}}) {
            OpRequest r;
            r.opType = "track.create";
            r.payload = {{"id", id}, {"kind", "audio"}, {"name", name}, {"index", id - 1}};
            r.label = std::string("Create ") + name;
            j.commit(r);
        }
        // A device with a parameter, written directly: no op creates a plugin
        // instance with parameter rows yet, and the review list must show one.
        store->db().exec("INSERT INTO device_chains(id, track_id) VALUES (1, 2)");
        store->db().exec("INSERT INTO devices(id, chain_id, ord, name) VALUES (7, 1, 0, 'EQ')");
        store->db().exec("INSERT INTO plugin_params(device_id, param_id, normalized_value) "
                         "VALUES (7, 'gain', 0.5)");
    }
    SQLite::Database& db() { return store->db(); }
};

OpRequest op(const char* type, Payload p, const char* label = "") {
    OpRequest r;
    r.opType = type;
    r.payload = std::move(p);
    r.label = label;
    return r;
}

Changeset threeOps(Store& s) {
    Changeset cs = begin(s, "make the bass sit lower and cut the EQ", "model-x 1.0", kT0);
    cs.ops.push_back(op("mixer.setVolume", {{"id", 2}, {"db", -6.0}}, "Bass -6 dB"));
    cs.ops.push_back(op("track.rename", {{"id", 2}, {"name", "Bass (quiet)"}}, "Rename Bass"));
    cs.ops.push_back(op("device.setParam", {{"dev", 7}, {"param", "gain"}, {"norm", 0.25}},
                        "EQ gain 0.25"));
    return cs;
}

std::int64_t count(Store& s, const char* sql) { return s.db().execAndGet(sql).getInt64(); }

std::string fileBytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// --- the guardrails ---------------------------------------------------------------------

void testGuardrails() {
    section("the guardrails (AI-AGENT 6): what the agent may emit, and the cap");
    check(agentMayEmit("mixer.setVolume") && agentMayEmit("device.setParam") &&
              agentMayEmit("remark.add"),
          "project edits are allowed");
    check(!agentMayEmit("transport.play") && !agentMayEmit("transport.seek"),
          "transport is performance, not an edit: refused");
    check(agentMayEmit("media.unlink") && agentMayEmit("media.relink"),
          "changing a media REFERENCE is allowed");
    check(!agentMayEmit("media.import"), "asserting what is on disk is not");
    check(!agentMayEmit("media.delete") && !agentMayEmit("no.suchOp"),
          "an op nobody registered is refused");
    // The internal restore ops replay a captured inverse past the forward
    // op's checks; each is registered and editable, and each is refused.
    for (const char* internal :
         {"automation.restoreLane", "automation.restoreData", "cc.restoreStream", "note.restoreNotes",
          "track.restoreRecording", "history.restoreState", "pluginRef.register", "pluginRef.unregister",
          "track.setFreeze", "group.setFreezeScope", "lane.restore", "chain.restoreMix",
          "capture.sessionPerformance", "capture.createMidi"}) {
        const auto* d = OpRegistry::instance().find(internal);
        check(d && d->scope == Scope::Edit && !d->ephemeral, std::string(internal) + " is a registered edit op");
        check(!agentMayEmit(internal), std::string(internal) + " is internal: the agent may not emit it");
    }
    check(agentMayEmit("controller.bind") && agentMayEmit("clip.split") && agentMayEmit("clip.join") &&
              agentMayEmit("arranger.splice"),
          "forward ops with no inverse of their own, or paired with each other, stay allowed");

    Fixture f("guard");
    if (!f.store) return;
    OpJournal journal(*f.store);
    check(journal.commit(op("marker.create", {{"id", 1}, {"pos", 0}})).ok,
          "the user can create a marker");
    check(journal.commit(op("marker.setPrompt", {{"id", 1}, {"text", "Original prompt"}})).ok,
          "the user can set the marker prompt");
    const auto markerHead = journal.headSeq();
    const auto markerBefore = edit::row(f.db(), "marker_details", 1).value();
    auto markerAfter = markerBefore;
    markerAfter["prompt"] = "New prompt";
    const auto splice = op("arranger.splice",
                           {{"id", 0}, {"changes", Payload::array({
                               {{"table", "marker_details"}, {"id", 1},
                                {"before", markerBefore}, {"after", markerAfter}}
                           })}});
    const auto spliceDelete = op("arranger.splice",
                                 {{"id", 0}, {"changes", Payload::array({
                                     {{"table", "marker_details"}, {"id", 1},
                                      {"before", markerBefore}, {"after", nullptr}}
                                 })}});
    for (const auto& edit : {op("marker.setPrompt", {{"id", 1}, {"text", "New prompt"}}),
                            op("marker.create", {{"id", 2}, {"pos", 0}, {"prompt", "New prompt"}}),
                            op("marker.delete", {{"id", 1}}),
                            splice, spliceDelete}) {
        auto markerEdit = begin(*f.store, "write a prompt", "m", kT0);
        markerEdit.ops.push_back(edit);
        check(preview(*f.store, markerEdit).refusal == Refusal::OpNotAllowed,
              edit.opType + " cannot write a prompt during an agent preview");
        const auto applied = apply(*f.store, markerEdit);
        check(applied.refusal == Refusal::OpNotAllowed && journal.headSeq() == markerHead,
              edit.opType + " cannot commit a prompt from an agent");
        if (applied.ok) check(History(*f.store).undo().ok, "restore the fixture before the next case");
    }
    check(agentMayEmit("marker.create") && !agentMayEmit("marker.setPrompt"),
          "marker creation stays available while setting prompts is reserved for the user");
    check(edit::row(f.db(), "marker_details", 1) == markerBefore,
          "the user's prompt stays as written");
    auto emptyPromptBefore = markerBefore;
    emptyPromptBefore["prompt"] = "";
    check(agentMayEmitPayload("arranger.splice",
                              {{"id", 0}, {"changes", Payload::array({
                                  {{"table", "marker_details"}, {"id", 1},
                                   {"before", emptyPromptBefore}, {"after", nullptr}}
                              })}}),
          "deleting a marker_details row with an empty prompt remains allowed");

    for (const auto& internalEdit :
         {op("history.restoreState", {{"state_hash", "0000"}}),
          op("pluginRef.register", {{"id", 99}, {"row", Payload::object()}})}) {
        auto blocked = begin(*f.store, "invoke internal op", "m", kT0);
        blocked.ops.push_back(internalEdit);
        check(preview(*f.store, blocked).refusal == Refusal::OpNotAllowed,
              internalEdit.opType + " is refused by preview");
        const auto applied = apply(*f.store, blocked);
        check(applied.refusal == Refusal::OpNotAllowed && journal.headSeq() == markerHead,
              internalEdit.opType + " cannot commit from an agent");
    }
    check(journal.commit(op("marker.create", {{"id", 3}, {"pos", 960}, {"note", "Plain note"}})).ok,
          "seed marker without a prompt");
    {
        auto deletePlain = begin(*f.store, "remove plain marker", "m", kT0);
        deletePlain.ops.push_back(op("marker.delete", {{"id", 3}}));
        check(preview(*f.store, deletePlain).ok && apply(*f.store, deletePlain).ok,
              "marker.delete remains allowed when the marker has an empty prompt");
    }
    check(edit::row(f.db(), "marker_details", 1) == markerBefore,
          "the prompted marker survived after deleting the plain marker");

    const auto baselineOps = count(*f.store, "SELECT COUNT(*) FROM ops");
    Changeset empty = begin(*f.store, "nothing", "m", kT0);
    check(preview(*f.store, empty).refusal == Refusal::Empty, "an empty changeset is refused");

    Changeset big = threeOps(*f.store);
    Limits two;
    two.maxOps = 2;
    const auto pr = preview(*f.store, big, two);
    check(pr.refusal == Refusal::TooManyOps, "three ops over a cap of two: preview refuses: " + pr.error);
    const auto ar = apply(*f.store, big, two);
    check(ar.refusal == Refusal::TooManyOps && count(*f.store, "SELECT COUNT(*) FROM ops") == baselineOps,
          "and so does apply, writing nothing");

    Changeset transport = begin(*f.store, "play it", "m", kT0);
    transport.ops.push_back(op("transport.play", Payload::object()));
    check(apply(*f.store, transport).refusal == Refusal::OpNotAllowed,
          "a transport op in a changeset is refused at apply");

    Changeset bad = begin(*f.store, "typo", "m", kT0);
    bad.ops.push_back(op("mixer.setVolume", {{"id", 2}, {"decibels", -6.0}}));
    check(preview(*f.store, bad).refusal == Refusal::Invalid,
          "a payload the schema would reject is refused before anything runs");

    // Inverse-only '_' keys bypass forward bounds checks and raw-row guards.
    // Agent preview/apply must reject them just like the remote control path.
    f.db().exec("INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) "
                "VALUES (70,2,'audio','Loop',0,960)");
    const auto fadeHead = journal.headSeq();
    Changeset fadeRestore = begin(*f.store, "reserved fade field", "m", kT0);
    fadeRestore.ops.push_back(op(
        "clip.setFades",
        {{"id", 70}, {"in", {{"ticks", 120}, {"curve", 1}}}, {"_restore", Payload::object()}}));
    const auto fadePr = preview(*f.store, fadeRestore);
    const auto fadeAr = apply(*f.store, fadeRestore);
    check(fadePr.refusal == Refusal::Invalid && fadePr.error.find("_restore internal field") != std::string::npos,
          "clip.setFades with _restore is refused at agent preview");
    check(fadeAr.refusal == Refusal::Invalid && fadeAr.error.find("_restore internal field") != std::string::npos &&
              journal.headSeq() == fadeHead &&
              count(*f.store, "SELECT fade_in_ticks FROM clips WHERE id = 70") == 0,
          "clip.setFades with _restore cannot commit from an agent changeset");
    Changeset fadeNormal = begin(*f.store, "valid fade", "m", kT0);
    fadeNormal.ops.push_back(op("clip.setFades", {{"id", 70}, {"in", {{"ticks", 120}, {"curve", 1}}}}));
    check(preview(*f.store, fadeNormal).ok, "ordinary clip.setFades without _restore stays allowed");
}

// --- preview ---------------------------------------------------------------------------

void testPreviewDoesNotWrite() {
    section("preview: the ops run, the diff is produced, the file is not written");
    Fixture f("preview");
    if (!f.store) return;
    Store& s = *f.store;
    const auto digestBefore = digestProject(s).text;
    const auto opsBefore = count(s, "SELECT COUNT(*) FROM ops");
    const auto headBefore = OpJournal(s).headSeq();
    s.db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
    const auto fileBefore = fileBytes(f.path);

    const auto p = preview(s, threeOps(s));
    check(p.ok, "the preview runs: " + p.error);
    check(digestProject(s).text == digestBefore, "the project is exactly as it was");
    check(count(s, "SELECT COUNT(*) FROM ops") == opsBefore && OpJournal(s).headSeq() == headBefore,
          "no op was logged and the head did not move");
    check(count(s, "SELECT normalized_value * 100 FROM plugin_params WHERE device_id = 7") == 50,
          "the parameter is still 0.5");
    s.db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
    check(fileBytes(f.path) == fileBefore, "the .adi's bytes are identical after a checkpoint");
    {
        // Another reader of the same file sees nothing either.
        SQLite::Database other(f.path.string(), SQLite::OPEN_READONLY);
        check(other.execAndGet("SELECT name FROM tracks WHERE id = 2").getString() == "Bass",
              "a second connection still reads 'Bass'");
    }

    // The text diff: the projection before and after.
    check(p.unifiedDiff.rfind("--- before\n+++ after\n@@ ", 0) == 0,
          "a unified diff with the usual headers:\n" + p.unifiedDiff);
    check(p.unifiedDiff.find("\n-trk Bass\n") != std::string::npos &&
              p.unifiedDiff.find("\n+trk \"Bass (quiet)\"\n") != std::string::npos &&
              p.unifiedDiff.find("\n+  vol -6.0\n") != std::string::npos,
          "the rename and the fader show in it:\n" + p.unifiedDiff);
    check(p.textBefore == textproj::projectStore(s).text && p.textAfter != p.textBefore,
          "`before` is the file as it is now, and `after` differs from it");

    // The structured list: before and after values, the parameter's especially.
    check(p.changes.size() == 3, "one entry per queued op");
    if (p.changes.size() == 3) {
        const auto& vol = p.changes[0];
        check(vol.label == "Bass -6 dB" && vol.targetKind == "mixer" && vol.targetId == 2,
              "the fader: label and target");
        check(vol.before && vol.before->at("db").get<double>() == 0.0 &&
                  vol.after && vol.after->at("db").get<double>() == -6.0,
              "the fader: 0 dB before, -6 dB after");
        const auto& gain = p.changes[2];
        check(gain.targetKind == "device" && gain.targetId == 7, "the parameter's target is device 7");
        check(gain.before && gain.before->at("norm").get<double>() == 0.5 &&
                  gain.after && gain.after->at("norm").get<double>() == 0.25,
              "the parameter: 0.5 before, 0.25 after -- the value the text projection "
              "cannot show until devices are projected");
    }

    // A creation has no before; a deletion no after.
    Changeset cd = begin(s, "add and remove", "m", kT0);
    cd.ops.push_back(op("track.create", {{"id", 3}, {"kind", "audio"}, {"name", "Pad"}}));
    cd.ops.push_back(op("track.delete", {{"id", 1}}));
    const auto p2 = preview(s, cd);
    check(p2.ok && p2.changes.size() == 2 && !p2.changes[0].before && p2.changes[0].after &&
              p2.changes[1].before && !p2.changes[1].after &&
              p2.changes[1].before->at("name") == "Keys",
          "a creation shows only after, a deletion only what it removes");
    check(count(s, "SELECT COUNT(*) FROM tracks") == 2, "and neither happened");

    s.db().exec("INSERT INTO tracks(id,kind,name) VALUES(9,'master','Main')");
    const auto before = digestProject(s).text;
    auto main = begin(s, "remove Main", "m", kT0);
    main.ops.push_back(op("track.delete", {{"id", 9}}));
    check(!preview(s, main).ok && !apply(s, main).ok && digestProject(s).text == before,
          "SC-01: a changeset cannot delete Main in either preview or apply");
}

void testBulkClipImpact() {
    section("AGT-09: measured clip writes, including cascades, count by distinct clip");
    Fixture f("clip-impact");
    if (!f.store) return;
    Store& s = *f.store;
    f.db().exec("INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
                "(1,1,'midi','One',0,960),(2,1,'midi','Two',960,960),"
                "(3,2,'midi','Three',0,960),(4,2,'midi','Four',960,960),(5,2,'midi','Five',1920,960)");
    const auto originalHead = OpJournal(s).headSeq();
    const auto originalOps = count(s, "SELECT COUNT(*) FROM ops");
    const auto originalDigest = digestProject(s).text;

    Limits limits;
    limits.measureClipImpact = true;
    auto renames = begin(s, "rename clips", "m", kT0);
    renames.ops = {op("clip.setName", {{"id", 1}, {"name", "Temporary"}}),
                   op("clip.setName", {{"id", 1}, {"name", "One"}})};
    const auto normal = preview(s, renames);
    check(normal.ok && !normal.bulkClipEdit, "measurement is opt-in");
    const auto one = preview(s, renames, limits);
    check(one.ok && one.bulkClipEdit == false, "one clip touched twice is exactly 20%: " + one.error);
    renames.ops.push_back(op("clip.setName", {{"id", 2}, {"name", "Temporary"}}));
    renames.ops.push_back(op("clip.setName", {{"id", 2}, {"name", "Two"}}));
    const auto two = preview(s, renames, limits);
    check(two.ok && two.bulkClipEdit == true && two.unifiedDiff.empty(),
          "two clips touched still count after their changes were reversed: " + two.error);

    auto remove = begin(s, "remove a track", "m", kT0);
    remove.ops.push_back(op("track.delete", {{"id", 1}}));
    const auto cascaded = preview(s, remove, limits);
    check(cascaded.ok && cascaded.bulkClipEdit == true,
          "the track delete also touches both clips it removes: " + cascaded.error);

    auto signatures = begin(s, "change clip signatures", "m", kT0);
    signatures.ops = {op("clip.setTimeSignature", {{"id", 1}, {"num", 3}, {"den", 4}}),
                      op("clip.setTimeSignature", {{"id", 2}, {"num", 3}, {"den", 4}})};
    const auto sideTable = preview(s, signatures, limits);
    check(sideTable.ok && sideTable.bulkClipEdit == true,
          "editing clip properties in a child table touches both clips: " + sideTable.error);

    auto marker = begin(s, "rename a marker", "m", kT0);
    marker.ops.push_back(op("marker.create", {{"id", 1}, {"pos", 0}, {"name", "Intro"}}));
    const auto nonClip = preview(s, marker, limits);
    check(nonClip.ok && nonClip.bulkClipEdit == false, "non-clip edits do not touch clips: " + nonClip.error);

    check(count(s, "SELECT COUNT(*) FROM ops") == originalOps && OpJournal(s).headSeq() == originalHead &&
              digestProject(s).text == originalDigest,
          "measured previews leave the head, op journal and project unchanged");
    check(count(s, "SELECT COUNT(*) FROM temp.sqlite_schema WHERE name LIKE 'adi_agent_%'") == 0,
          "rolling back also removes the temporary counter and triggers");

    Fixture fa("clip-impact-extended");
    if (!fa.store) return;
    Store& sa = *fa.store;
    fa.db().exec(
        "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES"
        "(1,1,'audio','A1',0,960),(2,1,'audio','A2',960,960),"
        "(3,2,'audio','A3',0,960),(4,2,'audio','A4',960,960),(5,2,'audio','A5',1920,960);"
        "INSERT INTO scenes(id,ord,name) VALUES(1,0,'S1'),(2,1,'S2');"
        "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,1,1),(2,1,3);"
        "INSERT INTO plugin_refs(id,format,uid,name,subtype) "
        "VALUES(2,'internal','org.adidaw.builtin.auto-filter','Auto Filter','effect');"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) "
        "VALUES(8,1,1,2,'AF1'),(9,1,2,2,'AF2');"
        "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,param_name,time_base,"
        "value_domain,unit,default_value,min_value,max_value,enabled,visible,height) VALUES"
        "(1,'device',8,'1','Type',0,'normalized','',0.0,0.0,1.0,1,0,0),"
        "(3,'device',9,'1','Type',0,'normalized','',0.0,0.0,1.0,1,0,0);"
        "CREATE TABLE IF NOT EXISTS object_info("
        "  id INTEGER PRIMARY KEY,"
        "  kind TEXT NOT NULL CHECK (kind IN ('track','clip','device','chain')),"
        "  track_id INTEGER UNIQUE REFERENCES tracks(id) ON DELETE CASCADE,"
        "  clip_id INTEGER UNIQUE REFERENCES clips(id) ON DELETE CASCADE,"
        "  device_id INTEGER UNIQUE REFERENCES devices(id) ON DELETE CASCADE,"
        "  chain_id INTEGER UNIQUE REFERENCES device_chains(id) ON DELETE CASCADE,"
        "  text TEXT NOT NULL CHECK (length(text)>0)"
        ") STRICT");
    const Payload pts = Payload::array({{{"frame", 0.0}, {"db", -6.0}, {"tension", 0.0}}});
    auto oneEnv = begin(sa, "one clip volume envelope", "m", kT0);
    oneEnv.ops = {op("clip.setVolumeEnvelope", {{"id", 1}, {"points", pts}})};
    const auto oneEnvPv = preview(sa, oneEnv, limits);
    check(oneEnvPv.ok && oneEnvPv.bulkClipEdit == false,
          "one clip volume envelope is exactly 20%: " + oneEnvPv.error);
    auto twoEnv = begin(sa, "two clip volume envelopes", "m", kT0);
    twoEnv.ops = {op("clip.setVolumeEnvelope", {{"id", 1}, {"points", pts}}),
                  op("clip.setVolumeEnvelope", {{"id", 2}, {"points", pts}})};
    const auto twoEnvPv = preview(sa, twoEnv, limits);
    check(twoEnvPv.ok && twoEnvPv.bulkClipEdit == true,
          "editing clip_volume_envelopes on >20% of clips marks bulkClipEdit: " + twoEnvPv.error);
    auto trackInfo = begin(sa, "track note", "m", kT0);
    trackInfo.ops = {op("info.setText", {{"kind", "track"}, {"id", 1}, {"text", "Lead"}}),
                     op("info.setText", {{"kind", "track"}, {"id", 2}, {"text", "Sub"}})};
    const auto trackInfoPv = preview(sa, trackInfo, limits);
    check(trackInfoPv.ok && trackInfoPv.bulkClipEdit == false,
          "track-scoped object_info rows do not count as clip touches: " + trackInfoPv.error);
    auto clipInfo = begin(sa, "clip notes", "m", kT0);
    clipInfo.ops = {op("info.setText", {{"kind", "clip"}, {"id", 1}, {"text", "Take 1"}}),
                    op("info.setText", {{"kind", "clip"}, {"id", 2}, {"text", "Take 2"}})};
    const auto clipInfoPv = preview(sa, clipInfo, limits);
    check(clipInfoPv.ok && clipInfoPv.bulkClipEdit == true,
          "clip-scoped object_info rows on >20% of clips mark bulkClipEdit: " + clipInfoPv.error);
    auto moveSlots = begin(sa, "move session clips", "m", kT0);
    moveSlots.ops = {op("session.setSlotClip", {{"track", 1}, {"scene", 2}, {"clip", 1}}),
                     op("session.setSlotClip", {{"track", 2}, {"scene", 2}, {"clip", 3}})};
    const auto moveSlotsPv = preview(sa, moveSlots, limits);
    check(moveSlotsPv.ok && moveSlotsPv.bulkClipEdit == true,
          "moving Session clips via clip_slots on >20% of clips marks bulkClipEdit: " + moveSlotsPv.error);
    edit::RowEdits nonClipExtEdits(fa.db());
    nonClipExtEdits.set("extensions", 101, arranger_loop::makeLoopRow(fa.db(), 101, {{"start", 0}, {"end", 960}}));
    nonClipExtEdits.set("extensions", 102,
                        edit::defaultRow(fa.db(), "extensions",
                                         {{"id", 102}, {"ns", "org.adidaw.builtin.auto-filter"}, {"key", "type_11"},
                                          {"scope_kind", "automation_lane"}, {"scope_id", 1},
                                          {"criticality", "essential"}, {"min_reader", 0}, {"data", nullptr}}));
    nonClipExtEdits.set("extensions", 103,
                        edit::defaultRow(fa.db(), "extensions",
                                         {{"id", 103}, {"ns", "org.adidaw.builtin.auto-filter"}, {"key", "type_11"},
                                          {"scope_kind", "automation_lane"}, {"scope_id", 3},
                                          {"criticality", "essential"}, {"min_reader", 0}, {"data", nullptr}}));
    auto nonClipExt = begin(sa, "non-clip extensions", "m", kT0);
    nonClipExt.ops = {op("arranger.splice", {{"id", 0}, {"changes", nonClipExtEdits.changes()}})};
    const auto nonClipExtPv = preview(sa, nonClipExt, limits);
    check(nonClipExtPv.ok && nonClipExtPv.bulkClipEdit == false,
          "non-clip extensions rows do not count as clip touches: " + nonClipExtPv.error);
    const auto scaleJson = Payload({{"root", 0}, {"scale", "Major"}, {"mask", 2741}}).dump();
    const std::vector<std::uint8_t> scaleBytes(scaleJson.begin(), scaleJson.end());
    edit::RowEdits clipExt(fa.db());
    clipExt.set("extensions", 104,
                edit::defaultRow(fa.db(), "extensions",
                                 {{"id", 104}, {"ns", clip_properties::scaleMemoryNamespace},
                                  {"key", clip_properties::scaleMemoryKey},
                                  {"scope_kind", "clip"}, {"scope_id", 1},
                                  {"criticality", "advisory"}, {"min_reader", 0},
                                  {"mime", "application/json"}, {"data", Payload::binary(scaleBytes)}}));
    clipExt.set("extensions", 105,
                edit::defaultRow(fa.db(), "extensions",
                                 {{"id", 105}, {"ns", clip_properties::scaleMemoryNamespace},
                                  {"key", clip_properties::scaleMemoryKey},
                                  {"scope_kind", "clip"}, {"scope_id", 3},
                                  {"criticality", "advisory"}, {"min_reader", 0},
                                  {"mime", "application/json"}, {"data", Payload::binary(scaleBytes)}}));
    auto clipExtCs = begin(sa, "clip extensions", "m", kT0);
    clipExtCs.ops = {op("arranger.splice", {{"id", 0}, {"changes", clipExt.changes()}})};
    const auto clipExtPv = preview(sa, clipExtCs, limits);
    check(clipExtPv.ok && clipExtPv.bulkClipEdit == true,
          "clip-scoped extensions rows on >20% of clips mark bulkClipEdit: " + clipExtPv.error);
}

void testDescribeByContent() {
    section("paired ops are told apart by content, not key count (R4.6)");
    Fixture f("describe");
    if (!f.store) return;
    Store& s = *f.store;
    // automation.createLane is {id,row} against the inverse {id,state}: two
    // keys each. Counting keys read it as a deletion with a null row and no
    // `after`; setLaneEnabled ({id,value} against {id,state}) lost its new value.
    automation::LaneSpec spec;
    spec.id = 1;
    spec.ownerId = 2;
    spec.paramRef = "volume";
    spec.paramName = "Volume";
    Changeset cs = begin(s, "automate the bass fader", "m", kT0);
    cs.ops.push_back(automation::createLane(spec));
    cs.ops.push_back(automation::setLaneEnabled(1, false));
    const auto p = preview(s, cs);
    check(p.ok && p.changes.size() == 2, "the lane ops preview: " + p.error);
    if (p.ok && p.changes.size() == 2) {
        const auto& created = p.changes[0];
        check(created.after && created.after->contains("row") &&
                  created.after->at("row").at("param_ref") == "volume",
              "createLane: `after` is the new lane's row");
        check(created.before && created.before->at("state").at("row").is_null(),
              "createLane: `before` says there was no lane");
        const auto& enabled = p.changes[1];
        check(enabled.before && enabled.before->at("state").at("row").at("enabled") == 1,
              "setLaneEnabled: `before` holds the lane as it was, enabled");
        check(enabled.after && enabled.after->at("value") == false,
              "setLaneEnabled: `after` holds the new value");
    }
    check(count(s, "SELECT COUNT(*) FROM automation_lanes") == 0, "and nothing was written");

    // clip.split is paired with clip.join, and its inverse has the payload's
    // keys ({id,changes}) with other values: a capture beside new values,
    // never a deletion with no `after`.
    s.db().exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,2,'audio',0,5765760)");
    const auto split = clip_edit::prepareSplit(s, 7, 17, {0, 2882880}, 48000);
    check(split.ok, "a split prepares: " + split.error);
    if (split.ok) {
        Changeset cut = begin(s, "split the bass clip", "m", kT0);
        for (const auto& r : split.requests) cut.ops.push_back(r);
        const auto ps = preview(s, cut);
        check(ps.ok, "the split previews: " + ps.error);
        bool seen = false;
        for (const auto& c : ps.changes) {
            if (c.opType != "clip.split") continue;
            seen = true;
            check(c.before && c.after && c.after->contains("changes"),
                  "clip.split shows before and after, not a deletion");
        }
        check(seen, "the preview lists the clip.split");
        check(count(s, "SELECT COUNT(*) FROM clips WHERE id=17") == 0, "and nothing was written");
    }
}

// --- apply ------------------------------------------------------------------------------

void testApplyIsOneStep() {
    section("apply: one transaction, actor agent, the request beside it, one undo");
    Fixture f("apply");
    if (!f.store) return;
    Store& s = *f.store;
    const auto cs = threeOps(s);
    const auto p = preview(s, cs);
    const auto opsBefore = count(s, "SELECT COUNT(*) FROM ops");

    const auto r = apply(s, cs);
    check(r.ok, "applied: " + r.error);
    check(textproj::projectStore(s).text == p.textAfter, "the result is what the preview showed");
    check(count(s, "SELECT COUNT(*) FROM ops") == opsBefore + 3, "three op rows");
    check(count(s, ("SELECT COUNT(DISTINCT txn_id) FROM ops WHERE seq > " +
                    std::to_string(opsBefore)).c_str()) == 1,
          "all three share ONE txn_id (AI-AGENT 6.2)");
    check(count(s, "SELECT COUNT(*) FROM ops WHERE actor = 'agent' AND actor_detail = 'model-x 1.0'") == 3,
          "every row says agent, and which model");
    SQLite::Statement req(s.db(),
        "SELECT request, actor_detail, created_utc FROM agent_requests WHERE txn_id = ?");
    req.bind(1, r.txnId);
    check(req.executeStep() && req.getColumn(0).getString() == "make the bass sit lower and cut the EQ" &&
              req.getColumn(1).getString() == "model-x 1.0" && req.getColumn(2).getInt64() == kT0,
          "the agent_requests row: the request, the model, the time passed in (6.8)");

    History h(s);
    check(h.undo().ok, "one Ctrl-Z");
    check(count(s, "SELECT COUNT(*) FROM tracks WHERE name = 'Bass'") == 1 &&
              count(s, "SELECT volume_db FROM mixer_strip WHERE track_id = 2") == 0 &&
              count(s, "SELECT normalized_value * 100 FROM plugin_params WHERE device_id = 7") == 50,
          "undoes all of it");
    check(!h.canUndo() || h.nextUndo()->actor != "agent", "and the step before it is not the agent's");
}

void testStale() {
    section("apply refuses a changeset whose head moved");
    Fixture f("stale");
    if (!f.store) return;
    Store& s = *f.store;
    const auto cs = threeOps(s);
    check(preview(s, cs).ok, "previewed on the current head");

    // The user keeps working while the proposal waits.
    OpJournal j(s);
    j.commit(op("track.setMute", {{"id", 1}, {"muted", true}}, "Mute Keys"));
    const auto opsNow = count(s, "SELECT COUNT(*) FROM ops");

    const auto r = apply(s, cs);
    check(!r.ok && r.refusal == Refusal::Stale, "refused as stale: " + r.error);
    check(r.error.find("stale") != std::string::npos, "and the message says so");
    check(count(s, "SELECT COUNT(*) FROM ops") == opsNow &&
              count(s, "SELECT COUNT(*) FROM agent_requests") == 0,
          "nothing was written");
    check(preview(s, cs).refusal == Refusal::Stale, "preview refuses it too");
    check(apply(s, threeOps(s)).ok, "rebuilt on the current head, it applies");
}

void testRequestRowIsInTheTransaction() {
    section("the request row lives or dies with the ops (SPEC 8.7)");
    {
        Fixture f("fail_op");
        if (!f.store) return;
        Store& s = *f.store;
        auto cs = threeOps(s);
        cs.ops.push_back(op("clip.delete", {{"id", 999}}, "a clip that is not there"));
        const auto r = apply(s, cs);
        check(!r.ok, "a failing fourth op fails the apply: " + r.error);
        check(count(s, "SELECT COUNT(*) FROM agent_requests") == 0,
              "and leaves no request row behind");
        check(count(s, "SELECT COUNT(*) FROM tracks WHERE name = 'Bass'") == 1 &&
                  count(s, "SELECT COUNT(*) FROM ops WHERE actor = 'agent'") == 0,
              "or any of the first three ops");
    }
    {
        Fixture f("fail_row");
        if (!f.store) return;
        Store& s = *f.store;
        // The txn id the apply will get is already taken in agent_requests --
        // a state only a bad writer produces, and exactly the failure that
        // must take the ops down with it.
        const auto next = count(s, "SELECT IFNULL(MAX(txn_id), 0) + 1 FROM ops");
        s.db().exec("INSERT INTO agent_requests(txn_id, request, created_utc) VALUES (" +
                    std::to_string(next) + ", 'someone else', 0)");
        const auto r = apply(s, threeOps(s));
        check(!r.ok, "a request row that cannot be written fails the apply");
        check(count(s, "SELECT COUNT(*) FROM ops WHERE actor = 'agent'") == 0 &&
                  count(s, "SELECT COUNT(*) FROM tracks WHERE name = 'Bass'") == 1,
              "and no op was committed without its request");
        check(count(s, "SELECT COUNT(*) FROM sqlite_temp_master WHERE name = 'adi_agent_request'") == 0,
              "the connection's temporary trigger is gone afterwards");
    }
}

void testMediaUnlinkLeavesTheFile() {
    section("unlinking media changes a reference and never the file (6.4)");
    Fixture f("media");
    if (!f.store) return;
    Store& s = *f.store;
    const auto audio = f.temp.path() / "kick.wav";
    { std::ofstream(audio, std::ios::binary) << "RIFF"; }
    s.db().exec("INSERT INTO media_files(id, hash_blake3, orig_name, rel_path) "
                "VALUES (4, '" + std::string(64, 'a') + "', 'kick.wav', 'kick.wav')");
    Changeset cs = begin(s, "remove the unused kick", "m", kT0);
    cs.ops.push_back(op("media.unlink", {{"id", 4}}));
    const auto r = apply(s, cs);
    check(r.ok, "media.unlink applies: " + r.error);
    check(count(s, "SELECT COUNT(*) FROM media_files") == 0, "the reference is gone");
    check(fs::exists(audio) && fs::file_size(audio) == 4, "the file on disk is untouched");
}

// --- the diff itself --------------------------------------------------------------------------

void testUnifiedDiff() {
    section("unifiedDiff: Myers, three lines of context");
    check(unifiedDiff("a\nb\n", "a\nb\n").empty(), "equal texts: no diff");
    const std::string a = "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n";
    const std::string b = "1\n2\n3\n4\nfive\n6\n7\n8\n9\n10\n11\n";
    const std::string expect =
        "--- before\n+++ after\n"
        "@@ -2,9 +2,10 @@\n"
        " 2\n 3\n 4\n-5\n+five\n 6\n 7\n 8\n 9\n 10\n+11\n";
    check(unifiedDiff(a, b) == expect, "two nearby changes, one hunk:\n" + unifiedDiff(a, b));
    const std::string far = "x\n1\n2\n3\n4\n5\n6\n7\n8\n9\n10\ny\n";
    const std::string farB = "X\n1\n2\n3\n4\n5\n6\n7\n8\n9\n10\nY\n";
    const auto d = unifiedDiff(far, farB);
    check(d == "--- before\n+++ after\n@@ -1,4 +1,4 @@\n-x\n+X\n 1\n 2\n 3\n"
               "@@ -9,4 +9,4 @@\n 8\n 9\n 10\n-y\n+Y\n",
          "two distant changes, two hunks:\n" + d);
    check(unifiedDiff("", "new\n") == "--- before\n+++ after\n@@ -0,0 +1 @@\n+new\n",
          "an empty before: " + unifiedDiff("", "new\n"));
}

void testJson() {
    section("the JSON changeset adi_tool propose reads");
    Fixture f("json");
    if (!f.store) return;
    std::string err;
    const Payload j = {{"request", "quieter"},
                       {"actorDetail", "model-x"},
                       {"createdUtc", kT0},
                       {"ops", {{{"op", "mixer.setVolume"}, {"payload", {{"id", 2}, {"db", -3.0}}},
                                 {"label", "Bass -3"}}}}};
    const auto cs = changesetFromJson(*f.store, j, err);
    check(cs && cs->ops.size() == 1 && cs->request == "quieter" && cs->baseHead == OpJournal(*f.store).headSeq(),
          "parsed, on the current head when none is given: " + err);
    Payload noReq = j;
    noReq.erase("request");
    check(!changesetFromJson(*f.store, noReq, err), "a changeset without its request is refused");
    Payload old = j;
    old["baseHead"] = 1;
    const auto staleCs = changesetFromJson(*f.store, old, err);
    check(staleCs && apply(*f.store, *staleCs).refusal == Refusal::Stale,
          "an explicit older baseHead is honoured -- and is stale");

    // Integers are int64s, as on the MCP path: an unsigned value above
    // INT64_MAX or a fraction is refused, never wrapped or truncated.
    const auto refused = [&](const char* key, const Payload& value, bool inOp) {
        Payload bad = j;
        if (inOp) bad["ops"][0][key] = value;
        else bad[key] = value;
        std::string why;
        return !changesetFromJson(*f.store, bad, why) && why.find(key) != std::string::npos;
    };
    const Payload huge = std::numeric_limits<std::uint64_t>::max();
    check(refused("baseHead", huge, false), "baseHead UINT64_MAX is refused, never read as -1");
    check(refused("baseHead", 3.7, false), "baseHead 3.7 is refused, never truncated to 3");
    check(refused("baseHead", "1", false), "baseHead \"1\" is refused");
    check(refused("createdUtc", huge, false), "createdUtc UINT64_MAX is refused");
    check(refused("targetId", huge, true), "targetId UINT64_MAX is refused");
    Payload whole = j;
    whole["baseHead"] = 1.0;
    whole["ops"][0]["targetId"] = 2;
    const auto wholeCs = changesetFromJson(*f.store, whole, err);
    check(wholeCs && wholeCs->baseHead == 1 && wholeCs->ops.at(0).targetId == 2,
          "a whole float is that integer, as JSON Schema reads it: " + err);
}

// --- a large project: what the preview costs --------------------------------------------------------

void testLargeProject() {
    section("a large project: the preview's cost, against a backup copy (ADR-0148)");
    Fixture f("large");
    if (!f.store) return;
    Store& s = *f.store;
    constexpr int kTracks = 200, kClipsPerTrack = 50;
    {
        SQLite::Transaction txn(s.db());
        for (int t = 3; t < 3 + kTracks; ++t) {
            s.db().exec("INSERT INTO tracks(id, kind, name, index_in_parent) VALUES (" +
                        std::to_string(t) + ", 'midi', 'T" + std::to_string(t) + "', " +
                        std::to_string(t) + ")");
            s.db().exec("INSERT INTO mixer_strip(track_id) VALUES (" + std::to_string(t) + ")");
            for (int c = 0; c < kClipsPerTrack; ++c) {
                const int id = t * 1000 + c;
                s.db().exec("INSERT INTO clips(id, track_id, kind, name, time_base, pos_ticks, "
                            "length_ticks) VALUES (" + std::to_string(id) + ", " +
                            std::to_string(t) + ", 'midi', 'C" + std::to_string(c) + "', 0, " +
                            std::to_string(static_cast<long long>(c) * 23063040) + ", 23063040)");
            }
        }
        txn.commit();
    }
    Changeset cs = begin(s, "one fader", "m", kT0);
    cs.ops.push_back(op("mixer.setVolume", {{"id", 100}, {"db", -2.5}}));

    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    const auto p = preview(s, cs);
    const auto previewMs = std::chrono::duration<double, std::milli>(clock::now() - t0).count();
    check(p.ok, "the preview runs on " + std::to_string(kTracks * kClipsPerTrack) + " clips");
    check(p.unifiedDiff.find("+  vol -2.5\n") != std::string::npos, "and finds the one change");

    const auto t1 = clock::now();
    const auto projMs = [&] {
        const auto a = textproj::projectStore(s);
        (void)a;
        return std::chrono::duration<double, std::milli>(clock::now() - t1).count();
    }();

    // The alternative ADR-0148 rejected: copy the file, commit on the copy.
    const auto copy = f.temp.path() / "copy.adi";
    const auto t2 = clock::now();
    {
        SQLite::Database dst(copy.string(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        sqlite3_backup* b = sqlite3_backup_init(dst.getHandle(), "main", s.db().getHandle(), "main");
        if (b) {
            sqlite3_backup_step(b, -1);
            sqlite3_backup_finish(b);
        }
    }
    const auto backupMs = std::chrono::duration<double, std::milli>(clock::now() - t2).count();
    std::printf("  info  %d clips: preview %.1f ms (one projection %.1f ms); a backup copy "
                "alone %.1f ms, before any projection\n",
                kTracks * kClipsPerTrack, previewMs, projMs, backupMs);
    // 60 s, not 20: a Debug build on an idle i7-4930K takes 22-24 s, and the
    // bound is against a hang, not a benchmark.
    check(previewMs < 60000.0, "the preview finishes in bounded time (under 60 s)");
}

std::vector<std::string> linesOf(const std::string& text) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at < text.size()) {
        const auto nl = text.find('\n', at);
        if (nl == std::string::npos) {
            out.push_back(text.substr(at));
            break;
        }
        out.push_back(text.substr(at, nl - at));
        at = nl + 1;
    }
    return out;
}

/// Applies a unified diff as unifiedDiff writes it; empty on a malformed one.
std::optional<std::vector<std::string>> applyDiff(const std::vector<std::string>& before, const std::string& diff) {
    std::vector<std::string> out;
    std::size_t next = 0;   // the next line of `before` not yet copied
    for (const auto& line : linesOf(diff)) {
        if (line.rfind("--- ", 0) == 0 || line.rfind("+++ ", 0) == 0) continue;
        if (line.rfind("@@ -", 0) == 0) {
            const auto comma = line.find_first_of(", ", 4);
            const auto first = std::stoul(line.substr(4, comma - 4));
            std::size_t count = 1;
            if (line[comma] == ',') count = std::stoul(line.substr(comma + 1, line.find(' ', comma) - comma - 1));
            const std::size_t start = count == 0 ? first : first - 1;
            if (start < next || start > before.size()) return std::nullopt;
            while (next < start) out.push_back(before[next++]);
            continue;
        }
        if (line.empty()) return std::nullopt;
        if (line[0] == ' ' || line[0] == '-') {
            if (next >= before.size() || before[next] != line.substr(1)) return std::nullopt;
            if (line[0] == ' ') out.push_back(before[next]);
            ++next;
        } else if (line[0] == '+') {
            out.push_back(line.substr(1));
        } else {
            return std::nullopt;
        }
    }
    while (next < before.size()) out.push_back(before[next++]);
    return out;
}

void testDiffStaysBounded() {
    section("the diff stays bounded: what a request touches cannot exhaust memory (ADR-0233)");
    // Every other line of 40,000 changed: an edit distance far past the
    // trace budget, which before cost (D+1) x 2(N+M) words -- gigabytes.
    std::string before, after;
    for (int i = 0; i < 40000; ++i) {
        before += "line " + std::to_string(i) + "\n";
        after += std::string(i % 2 ? "changed " : "line ") + std::to_string(i) + "\n";
    }
    const auto t0 = std::chrono::steady_clock::now();
    const std::string coarse = unifiedDiff(before, after);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    const auto applied = applyDiff(linesOf(before), coarse);
    check(applied && *applied == linesOf(after), "past the budget the diff is coarser, and still correct");
    check(ms < 60000, "and it finishes (" + std::to_string(ms) + " ms)");

    // A contiguous block deleted from a long text: the common prefix and
    // suffix are trimmed, so the diff is exact and cheap.
    std::string longBefore, longAfter;
    for (int i = 0; i < 30000; ++i) {
        longBefore += "row " + std::to_string(i) + "\n";
        if (i < 10000 || i >= 20000) longAfter += "row " + std::to_string(i) + "\n";
    }
    const std::string cut = unifiedDiff(longBefore, longAfter);
    const auto cutApplied = applyDiff(linesOf(longBefore), cut);
    std::size_t minus = 0, plus = 0;
    for (const auto& l : linesOf(cut)) {
        if (l.rfind("-row", 0) == 0) ++minus;
        if (l.rfind("+row", 0) == 0) ++plus;
    }
    check(cutApplied && *cutApplied == linesOf(longAfter) && minus == 10000 && plus == 0,
          "ten thousand lines deleted in one block: exactly those, nothing re-inserted");
}

int runAll() {
    std::printf("adi_changeset_tests -- ADR-0145 d9, AI-AGENT 6, ADR-0148\n\n");
    testGuardrails();
    testPreviewDoesNotWrite();
    testBulkClipImpact();
    testDescribeByContent();
    testApplyIsOneStep();
    testStale();
    testRequestRowIsInTheTransaction();
    testMediaUnlinkLeavesTheFile();
    testUnifiedDiff();
    testDiffStaysBounded();
    testJson();
    testLargeProject();
    std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks,
                g_failures);
    return g_failures ? 1 : 0;
}

}  // namespace

int main() {
    // Unbuffered, so the last line before a crash survives (see test_history).
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        return runAll();
    } catch (const std::exception& e) {
        std::printf("\nFAILED -- exception escaped: %s\n", e.what());
        return 1;
    }
}
