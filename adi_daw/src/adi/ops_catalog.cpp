// SPDX-License-Identifier: GPL-3.0-or-later
//
// The op catalogue. OPS.md §9 is the specification; this is what is built.
//
// Separate from ops.cpp because the machinery is finished and this is not: the
// catalogue is heading for 174 entries and the registry, codec and journal are
// not going to grow with it.
//
// Two rules govern every handler here, and both are easy to break by accident:
//
//   ADR-0021  An op never reads ambient state. Every value it acts on is in its
//             payload, INCLUDING the ids of objects it creates. The round-trip
//             corpus catches a violation and nothing else does.
//   OPS.md §6.1  The inverse is built from the state ABOUT TO BE OVERWRITTEN,
//             before apply, in the same transaction.

#include "adi/split_pan_ops.hpp"
#include "adi/json_reader.hpp"
#include "adi/track_colours.hpp"
#include "adi/device_key_routes.hpp"
#include "adi/panel_axes.hpp"
#include "adi/clip_commands.hpp"
#include "adi/engine/launch_ops.hpp"
#include "adi/engine/timeline_clip_sql.hpp"
#include "adi/session_ops.hpp"
#include "adi/session_performance_capture.hpp"
#include "adi/clip_image.hpp"
#include "adi/row_capture.hpp"
#include "adi/clip_edit_ops.hpp"
#include "adi/clip_volume.hpp"
#include "adi/edit_plan.hpp"
#include "adi/edit_rows.hpp"
#include "adi/edit_time.hpp"
#include "adi/blob.hpp"
#include "adi/automation_edits.hpp"
#include "adi/automation_lanes.hpp"
#include "adi/controller_lanes.hpp"
#include "adi/note_flags_ops.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/midi_capture.hpp"
#include "adi/controller_maps.hpp"
#include "adi/freeze_groups.hpp"
#include "adi/freeze_state.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/note_transforms.hpp"
#include "adi/note_diff_ops.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/cue_settings.hpp"
#include "adi/transport_settings.hpp"
#include "adi/auto_fades.hpp"
#include "adi/marker_ops.hpp"
#include "adi/midi_output_route.hpp"
#include "adi/engine/plan.hpp"
#include "adi/store_rows.hpp"
#include "adi/track_audio_input.hpp"
#include "adi/track_audio_output.hpp"
#include "adi/track_recording.hpp"
#include "adi/return_send_tap.hpp"
#include "adi/clip_property_ops.hpp"
#include "adi/ui/scales.hpp"
#include "adi/pitch_edit_store.hpp"
#include "adi/summing_flavors.hpp"
#include "adi/track_image.hpp"
#include "adi/tuning_ops.hpp"
#include "adi/history_roots.hpp"
#include "adi/take_lane_ops.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <set>
#include <optional>
#include <string>
#include <string_view>
#include <limits>
#include <vector>

namespace adi {
namespace {

// ---------------------------------------------------------------------------
// Scalar setters, from a table
// ---------------------------------------------------------------------------
//
// Most of P0 is "set one column on one row; the inverse is the old value". That
// is 24 ops whose handlers would be textually identical apart from two strings.
// Written out, one of them eventually gets a copy-paste error in the WHERE
// clause and silently edits the wrong row. Generated from a table, that failure
// mode does not exist -- and adding the 25th is one line.

struct ScalarSpec {
    const char* op;        // "track.setMute"
    const char* summary;
    const char* table;     // "tracks"
    const char* idCol;     // "id" -- mixer_strip keys on track_id
    const char* col;       // "muted"
    const char* key;       // payload key holding the new value
    FieldType type;
    EngineImpact impact;
    bool coalescable;
};

constexpr ScalarSpec kScalars[] = {
    // --- tracks ---------------------------------------------------------
    {"track.rename", "Rename a track", "tracks", "id", "name", "name",
     FieldType::Text, EngineImpact::None, false},
    {"track.setMute", "Mute or unmute a track", "tracks", "id", "muted", "muted",
     FieldType::Bool, EngineImpact::Snapshot, false},
    {"track.setSolo", "Solo or unsolo a track", "tracks", "id", "soloed", "soloed",
     FieldType::Bool, EngineImpact::Snapshot, false},
    {"track.setSoloDefeat", "Exempt a track from solo", "tracks", "id",
     "solo_defeat", "defeat", FieldType::Bool, EngineImpact::Snapshot, false},
    {"track.setArm", "Arm a track for recording", "tracks", "id", "record_armed",
     "armed", FieldType::Bool, EngineImpact::GraphRebuild, false},
    {"track.setMonitorMode", "Set input monitoring", "tracks", "id",
     "monitor_mode", "mode", FieldType::Int, EngineImpact::GraphRebuild, false},
    {"track.setInput", "Set a track's input source", "tracks", "id", "input_ref",
     "input", FieldType::Text, EngineImpact::GraphRebuild, false},
    {"track.setTimeBase", "Switch a track between musical and linear time",
     "tracks", "id", "time_base", "base", FieldType::Int, EngineImpact::Snapshot, false},
    {"track.setKind", "Turn an empty audio track into a MIDI track, or back", "tracks", "id", "kind", "kind",
     FieldType::Text, EngineImpact::GraphRebuild, false},
    {"track.setColor", "Recolour a track", "tracks", "id", "color", "color",
     FieldType::Int, EngineImpact::None, false},
    {"track.setLocked", "Lock or unlock a track", "tracks", "id", "locked",
     "locked", FieldType::Bool, EngineImpact::None, false},
    {"track.setAutomationMode", "Set the automation mode", "tracks", "id",
     "automation_mode", "mode", FieldType::Int, EngineImpact::None, false},
    {"track.reorder", "Move a track within its parent", "tracks", "id",
     "index_in_parent", "index", FieldType::Int, EngineImpact::Snapshot, false},

    // --- rack chains ----------------------------------------------------
    {"chain.setMute", "Mute or unmute a rack chain", "device_chains", "id", "muted", "muted",
     FieldType::Bool, EngineImpact::Snapshot, false},
    {"chain.setSolo", "Solo or unsolo a rack chain", "device_chains", "id", "soloed", "soloed",
     FieldType::Bool, EngineImpact::Snapshot, false},
    // --- clips ----------------------------------------------------------
    // --- devices (OPS.md 9.7) -------------------------------------------
    // The three that ARE a single column. The other six are hand-written
    // below; a device that carries parameter values and opaque state is not
    // a function of one row.
    {"device.setEnabled", "Enable or bypass a device", "devices", "id",
     "enabled", "enabled", FieldType::Bool, EngineImpact::Snapshot, false},
    {"device.rename", "Rename a device", "devices", "id", "name", "name",
     FieldType::Text, EngineImpact::None, false},
    // GraphRebuild, not Snapshot: a latency change moves every compensated
    // node downstream of it, so the schedule is recomputed (ADR-0058,
    // ADR-0066). Reporting it as a snapshot would leave the old compensation
    // in force and shift audio that was aligned.
    {"device.setLatency", "Set a device's reported latency", "devices", "id",
     "latency_samples", "latency", FieldType::Int, EngineImpact::GraphRebuild, false},

    {"clip.setName", "Rename a clip", "clips", "id", "name", "name",
     FieldType::Text, EngineImpact::None, false},
    {"clip.setMute", "Mute or unmute a clip", "clips", "id", "muted", "muted",
     FieldType::Bool, EngineImpact::Snapshot, false},
    {"clip.setGain", "Set a clip's gain", "clips", "id", "gain_db", "gain",
     FieldType::Real, EngineImpact::Snapshot, true},
    {"audioClip.setTranspose", "Set an audio clip's pitch", "audio_clips", "clip_id", "transpose_semis", "semitones",
     FieldType::Real, EngineImpact::Snapshot, true},
    {"clip.setColor", "Recolour a clip", "clips", "id", "color", "color",
     FieldType::Int, EngineImpact::None, false},

    // --- mixer (keyed on track_id, not id) --------------------------------
    {"mixer.setVolume", "Set a channel's fader", "mixer_strip", "track_id",
     "volume_db", "db", FieldType::Real, EngineImpact::Snapshot, true},
    {"mixer.setPan", "Set a channel's pan", "mixer_strip", "track_id", "pan",
     "pan", FieldType::Real, EngineImpact::Snapshot, true},
    {"mixer.setWidth", "Set a channel's stereo width", "mixer_strip", "track_id",
     "width", "width", FieldType::Real, EngineImpact::Snapshot, true},
    {"mixer.setInputGain", "Set a channel's input gain", "mixer_strip",
     "track_id", "input_gain_db", "db", FieldType::Real, EngineImpact::Snapshot, true},
    {"mixer.setPhaseInvert", "Invert a channel's phase", "mixer_strip",
     "track_id", "phase_invert", "inverted", FieldType::Bool,
     EngineImpact::Snapshot, false},
    // ADR-0172. Samples at the project's rate, positive late, negative early.
    // GraphRebuild, for device.setLatency's reason: the engine plays a delay
    // as latency, and a latency change moves the compensation downstream.
    {"mixer.setDelay", "Delay or advance a channel", "mixer_strip", "track_id",
     "delay_samples", "samples", FieldType::Int, EngineImpact::GraphRebuild, true},

    // --- routing ----------------------------------------------------------
    {"routing.setGain", "Set a connection's gain", "routing", "id", "gain_db",
     "db", FieldType::Real, EngineImpact::Snapshot, true},
    {"routing.setPan", "Set a connection's pan", "routing", "id", "pan", "pan",
     FieldType::Real, EngineImpact::Snapshot, true},
    {"routing.setEnabled", "Enable or disable a connection", "routing", "id",
     "enabled", "enabled", FieldType::Bool, EngineImpact::Snapshot, false},
    {"routing.setPreFader", "Move a send pre or post fader", "routing", "id",
     "pre_fader", "pre", FieldType::Bool, EngineImpact::GraphRebuild, false},
};

constexpr std::size_t kScalarCount = std::size(kScalars);

void bindValue(SQLite::Statement& st, int idx, const Payload& v, FieldType t) {
    if (v.is_null()) { st.bind(idx); return; }
    switch (t) {
        case FieldType::Bool: st.bind(idx, v.get<bool>() ? 1 : 0); break;
        case FieldType::Int:  st.bind(idx, v.get<std::int64_t>()); break;
        case FieldType::Real: st.bind(idx, v.get<double>()); break;
        default:              st.bind(idx, v.get<std::string>()); break;
    }
}

Payload readValue(const SQLite::Column& c, FieldType t) {
    if (c.isNull()) return nullptr;
    switch (t) {
        case FieldType::Bool: return c.getInt() != 0;
        case FieldType::Int:  return c.getInt64();
        case FieldType::Real: return c.getDouble();
        default:              return c.getString();
    }
}

bool otherMainOutput(SQLite::Database& db, std::int64_t track, std::int64_t route) {
    SQLite::Statement other(db, "SELECT 1 FROM routing WHERE src_kind='track' AND src_id=? "
                                "AND dst_kind='track' AND kind='main' AND enabled<>0 AND id<>? LIMIT 1");
    other.bind(1, track);
    other.bind(2, route);
    return other.executeStep();
}

// SC-567 (ADR-0283 d2): Live turns an empty audio track into a MIDI track, and an empty MIDI one
// into an audio track, when content of the other kind lands on it. Undo and Redo restore any of the
// three kinds exactly; a new submission makes only those two changes, and only on a track holding no
// clip (in any lane or slot) and no device (a chain left by a deleted device holds nothing).
void checkKindChange(const OpContext& c, const Payload& p) {
    const auto& kind = p.at("kind").get_ref<const std::string&>();
    const auto id = p.at("id").get<std::int64_t>();
    SQLite::Statement row(c.db, "SELECT kind, EXISTS(SELECT 1 FROM clips WHERE track_id=?1) OR EXISTS(SELECT 1 "
                                "FROM devices JOIN device_chains ON device_chains.id=devices.chain_id "
                                "WHERE device_chains.track_id=?1), input_ref FROM tracks WHERE id=?1");
    row.bind(1, id);
    if (!row.executeStep()) throw std::runtime_error("no such track");
    const auto old = row.getColumn(0).getString();
    const auto plays = [](std::string_view k) { return k == "audio" || k == "midi" || k == "instrument"; };
    if (!plays(old) || !plays(kind)) throw std::runtime_error("only an audio, MIDI or instrument track changes kind");
    if (c.replay) return;
    if ((old == "audio") == (kind == "audio") || kind == "instrument")
        throw std::runtime_error("an audio track becomes a MIDI track, and a MIDI track an audio track");
    if (row.getColumn(1).getInt() != 0) throw std::runtime_error("a track that holds clips or devices keeps its kind");
    // What the old kind routed would be invalid on the new one, so it goes first, in the same batch:
    // the input, an audio track's Audio From, a MIDI track's MIDI To.
    bool routed = !row.getColumn(2).isNull();
    if (old != "audio" && c.db.tableExists("midi_track_outputs")) {
        SQLite::Statement internal(c.db, "SELECT 1 FROM midi_track_outputs WHERE track_id=?1 OR destination_track_id=?1");
        internal.bind(1, id);
        routed = routed || internal.executeStep();
    }
    if (old == "audio" && c.db.tableExists("track_inputs")) {
        SQLite::Statement audioFrom(c.db, "SELECT 1 FROM track_inputs WHERE track_id=?");
        audioFrom.bind(1, id);
        routed = routed || audioFrom.executeStep();
    }
    SQLite::Statement midiTo(c.db, "SELECT channel_map FROM routing WHERE src_kind='track' AND src_id=? AND "
                                   "dst_kind='hw_out' AND dst_id=0 AND kind='main' AND channel_map IS NOT NULL");
    midiTo.bind(1, id);
    while (old != "audio" && !routed && midiTo.executeStep()) {
        const auto channels = midiTo.getColumn(0);
        routed = rows::decodeMidiOutput({static_cast<const std::byte*>(channels.getBlob()),
                                         static_cast<std::size_t>(channels.getBytes())}).has_value();
    }
    if (routed) throw std::runtime_error("clear the track's input and its Audio From or MIDI To before it changes kind");
}

int renameDevice(SQLite::Database& db, std::int64_t id, SQLite::Statement& update);

template <std::size_t I>
bool scalarApply(OpContext& c, const Payload& p, std::string& err) {
    constexpr auto& S = kScalars[I];
    try {
        if constexpr (std::string_view(S.op) == "track.setKind")
            checkKindChange(c, p);
        if constexpr (std::string_view(S.op) == "routing.setEnabled") {
            if (!c.replay && p.at("enabled").get<bool>()) {
                const auto id = detail::signedInteger(p.at("id"));
                SQLite::Statement track(c.db, "SELECT src_id FROM routing WHERE id=? AND "
                    "src_kind='track' AND dst_kind='track' AND kind='main' AND enabled=0");
                track.bind(1, id);
                if (track.executeStep() && otherMainOutput(c.db, track.getColumn(0).getInt64(), id))
                    throw std::runtime_error("track already has an enabled main output");
            }
        }
        if constexpr (std::string_view(S.op) == "clip.setGain") {
            const auto gain = p.at("gain").get<double>();
            if (!c.replay && (!std::isfinite(gain) || std::abs(gain) > 120.))
                throw std::runtime_error("clip gain must be between -120 and 120 dB");
        }
        if constexpr (std::string_view(S.op) == "audioClip.setTranspose") {
            if (!c.replay && !(std::abs(p.at("semitones").get<double>()) <= 48.))
                throw std::runtime_error("clip pitch must be between -48 and 48 semitones");
        }
        SQLite::Statement st(c.db, std::string("UPDATE ") + S.table + " SET " + S.col +
                                       " = ? WHERE " + S.idCol + " = ?");
        bindValue(st, 1, p.at(S.key), S.type);
        const auto rowId = p.at("id").get<std::int64_t>();
        st.bind(2, rowId);
        const int changed = std::string_view(S.op) == "device.rename" ? renameDevice(c.db, rowId, st) : st.exec();
        if (changed == 0) { err = std::string("no such row in ") + S.table; return false; }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

template <std::size_t I>
bool scalarInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    constexpr auto& S = kScalars[I];
    try {
        if constexpr(std::string_view(S.op)=="routing.setPreFader")
            if(!allowSendEdgeTapEdit(c.db,p.at("id").get<std::int64_t>(),p.at("pre").get<bool>(),err))return false;

        SQLite::Statement st(c.db, std::string("SELECT ") + S.col + " FROM " + S.table +
                                       " WHERE " + S.idCol + " = ?");
        st.bind(1, p.at("id").get<std::int64_t>());
        if (!st.executeStep()) { err = std::string("no such row in ") + S.table; return false; }
        inv = Payload::object();
        inv["id"] = p.at("id");
        inv[S.key] = readValue(st.getColumn(0), S.type);
        return true;   // symmetric
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// Field arrays for the generated ops. Two shapes cover all of them: the value
// is required, except where NULL is meaningful (a track with no parent is at
// the top level, and that is a real state rather than an omission).
template <std::size_t I>
constexpr std::array<Field, 2> scalarFields() {
    return {Field{"id", FieldType::Int, true},
            Field{kScalars[I].key, kScalars[I].type,
                  std::string_view(kScalars[I].col) != "parent_id" &&
                      std::string_view(kScalars[I].col) != "input_ref" &&
                      std::string_view(kScalars[I].col) != "color"}};
}

template <std::size_t I>
const std::array<Field, 2>& scalarFieldsStorage() {
    static const std::array<Field, 2> f = scalarFields<I>();
    return f;
}

template <std::size_t I>
constexpr OpDescriptor makeScalar() {
    return OpDescriptor{kScalars[I].op,
                        kScalars[I].summary,
                        Scope::Edit,
                        kScalars[I].impact,
                        {},
                        kScalars[I].coalescable,
                        false,
                        &scalarApply<I>,
                        &scalarInverse<I>,
                        ""};
}

template <std::size_t... Is>
void appendScalars(std::vector<OpDescriptor>& out, std::index_sequence<Is...>) {
    (
        [&] {
            auto d = makeScalar<Is>();
            d.fields = scalarFieldsStorage<Is>();
            out.push_back(d);
        }(),
        ...);
}

// ---------------------------------------------------------------------------
// ADR-0174: native analog summing on a group. The row is made on first use and
// an op that finds none reads the DDL's defaults, so "no row" and "a row of
// defaults" are the same state and the inverse of either restores it.
// ---------------------------------------------------------------------------

bool summingOnGroup(OpContext& c, std::int64_t id, std::string& err) {
    SQLite::Statement st(c.db, "SELECT kind FROM tracks WHERE id = ?");
    st.bind(1, id);
    if (!st.executeStep()) { err = "no such track"; return false; }
    const std::string kind = st.getColumn(0).getString();
    if (kind != "group" && kind != "master") {
        err = "summing is only on a group or master track";
        return false;
    }
    return true;
}

template <typename Bind>
bool summingSet(OpContext& c, const Payload& p, const char* col, Bind bind, std::string& err) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        if (!summingOnGroup(c, id, err)) return false;
        SQLite::Statement st(c.db, std::string("INSERT INTO group_summing(track_id, ") + col +
                                       ") VALUES (?, ?) ON CONFLICT(track_id) DO UPDATE SET " + col +
                                       " = excluded." + col);
        st.bind(1, id);
        bind(st);
        st.exec();
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool summingInverse(OpContext& c, const Payload& p, const char* col, const char* key, FieldType t,
                    Payload dflt, Payload& inv, std::string& err) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        if (!summingOnGroup(c, id, err)) return false;
        SQLite::Statement st(c.db, std::string("SELECT ") + col + " FROM group_summing WHERE track_id = ?");
        st.bind(1, id);
        inv = Payload::object();
        inv["id"] = id;
        inv[key] = st.executeStep() ? readValue(st.getColumn(0), t) : std::move(dflt);
        return true;   // symmetric
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool summingEnabledApply(OpContext& c, const Payload& p, std::string& err) {
    const bool on = p.at("enabled").get<bool>();
    return summingSet(c, p, "enabled", [on](SQLite::Statement& st) { st.bind(2, on ? 1 : 0); }, err);
}
bool summingEnabledInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    return summingInverse(c, p, "enabled", "enabled", FieldType::Bool, false, inv, err);
}
bool summingFlavorApply(OpContext& c, const Payload& p, std::string& err) {
    const std::string key = p.at("flavor").get<std::string>();
    if (findSummingFlavor(key) == nullptr) { err = "no summing flavour '" + key + "'"; return false; }
    return summingSet(c, p, "flavor", [&key](SQLite::Statement& st) { st.bind(2, key); }, err);
}
bool summingFlavorInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    return summingInverse(c, p, "flavor", "flavor", FieldType::Text, std::string(kDefaultSummingFlavor),
                          inv, err);
}
bool summingDriveApply(OpContext& c, const Payload& p, std::string& err) {
    const double db = p.at("db").get<double>();
    if (!(db >= kSummingDriveMinDb && db <= kSummingDriveMaxDb)) {
        err = "summing drive must be between -12 and +24 dB";
        return false;
    }
    return summingSet(c, p, "drive_db", [db](SQLite::Statement& st) { st.bind(2, db); }, err);
}
bool summingDriveInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    return summingInverse(c, p, "drive_db", "db", FieldType::Real, 0.0, inv, err);
}

// ---------------------------------------------------------------------------
// Hand-written: creation, deletion, and anything touching a blob
// ---------------------------------------------------------------------------

// SC-362: remember the Set choice independently of a clip's active or remembered scale.
static Payload songScale(SQLite::Database& db) {
    SQLite::Statement read(db, "SELECT enabled,root,scale_id FROM project_scale_mode WHERE project_id=1");
    if (read.executeStep())
        return {{"enabled", read.getColumn(0).getInt() != 0}, {"root", read.getColumn(1).getInt()},
                {"scale", read.getColumn(2).getString()}};
    return {{"enabled", true}, {"root", 0}, {"scale", "major"}};
}
bool setScaleModeApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto root = p.at("root").get<std::int64_t>();
        const auto& name = p.at("scale").get_ref<const std::string&>();
        const bool enabled = p.at("enabled").get<bool>();
        if (root < 0 || root > 11 || !ui::findScale(name)) {
            err = "Unknown root or scale";
            return false;
        }
        if (enabled && root == 0 && name == "major")
            c.db.exec("DELETE FROM project_scale_mode WHERE project_id=1");
        else {
            SQLite::Statement write(c.db, "INSERT OR REPLACE INTO project_scale_mode(project_id,enabled,root,scale_id) VALUES(1,?,?,?)");
            write.bind(1, enabled ? 1 : 0);
            write.bind(2, root);
            write.bind(3, name);
            write.exec();
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool setScaleModeInverse(OpContext& c, const Payload&, Payload& inv, std::string& err) {
    try {
        if (!c.db.tableExists("project_scale_mode")) {
            err = "Scale Mode requires the staged project format";
            return false;
        }
        inv = songScale(c.db);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// SC-361. Only the staged schema can accept a ruler choice. Time needs no row.
bool setTimeRulerApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto format = p.at("format").get<std::int64_t>();
        if (format < 0 || format > 5) {
            err = "Unknown time ruler format";
            return false;
        }
        if (!format)
            c.db.exec("DELETE FROM project_time_ruler WHERE project_id=1");
        else {
            SQLite::Statement write(c.db, "INSERT OR REPLACE INTO project_time_ruler(project_id,format) VALUES(1,?)");
            write.bind(1, format);
            write.exec();
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool setTimeRulerInverse(OpContext& c, const Payload&, Payload& inv, std::string& err) {
    try {
        if (!c.db.tableExists("project_time_ruler")) {
            err = "Time Ruler Format requires the staged project format";
            return false;
        }
        SQLite::Statement read(c.db, "SELECT format FROM project_time_ruler WHERE project_id=1");
        inv = {{"format", read.executeStep() ? read.getColumn(0).getInt() : 0}};
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool setProjectNameApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        SQLite::Statement st(c.db, "UPDATE project SET name = ? WHERE id = 1");
        st.bind(1, p.at("name").get<std::string>());
        return st.exec() >= 0;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool setProjectNameInverse(OpContext& c, const Payload&, Payload& inv, std::string& err) {
    try {
        SQLite::Statement st(c.db, "SELECT name FROM project WHERE id = 1");
        inv = Payload::object();
        inv["name"] = st.executeStep() ? st.getColumn(0).getString() : std::string{};
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// N38: win owns the native nullable tracks.role format/migration. Refuse a
// write on older schemas; readers can still show an unassigned role.
bool hasTrackRole(SQLite::Database& db) {
    SQLite::Statement columns(db,"PRAGMA table_info(tracks)");
    while(columns.executeStep())if(columns.getColumn(1).getString()=="role")return true;
    return false;
}
bool knownRole(const Payload& role) {
    return role.is_null() || (role.is_string() && (role=="kick" || role=="bass" || role=="vocal" || role=="reference"));
}
bool trackRoleValue(OpContext& c,const Payload& p,Payload& role,std::string& err) {
    if(!hasTrackRole(c.db)){err="tracks.role format migration has not landed";return false;}
    if(p.at("id").get<std::int64_t>()<=0){err="track role needs a positive id";return false;}
    role=p.value("role",Payload(nullptr));
    if(!knownRole(role)){err="unknown track role";return false;}
    SQLite::Statement row(c.db,"SELECT kind,role FROM tracks WHERE id=?");row.bind(1,p.at("id").get<std::int64_t>());
    if(!row.executeStep()){err="no such track";return false;}
    if(!role.is_null()) {
        const auto kind=row.getColumn(0).getString();
        if(kind!="audio" && kind!="midi" && kind!="instrument" && kind!="group" && kind!="return"){err="track kind cannot be an anchor role";return false;}
        if(role=="reference") {
            SQLite::Statement other(c.db,"SELECT 1 FROM tracks WHERE role='reference' AND id<>? LIMIT 1");other.bind(1,p.at("id").get<std::int64_t>());
            if(other.executeStep()){err="clear the existing reference role in the same batch first";return false;}
        }
    }
    return true;
}
bool trackRoleApply(OpContext& c,const Payload& p,std::string& err) {
    try {
        Payload role;if(!trackRoleValue(c,p,role,err))return false;
        SQLite::Statement update(c.db,"UPDATE tracks SET role=? WHERE id=?");
        if(role.is_null())update.bind(1);else update.bind(1,role.get<std::string>());
        update.bind(2,p.at("id").get<std::int64_t>());return update.exec()==1;
    }catch(const std::exception& exception){err=exception.what();return false;}
}
bool trackRoleInverse(OpContext& c,const Payload& p,Payload& inverse,std::string& err) {
    try {
        Payload role;if(!trackRoleValue(c,p,role,err))return false;
        SQLite::Statement row(c.db,"SELECT role FROM tracks WHERE id=?");row.bind(1,p.at("id").get<std::int64_t>());
        if(!row.executeStep()){err="no such track";return false;}
        Payload previous=nullptr;if(!row.getColumn(0).isNull())previous=row.getColumn(0).getString();
        if(!knownRole(previous)){err="unrecognized stored track role retained";return false;}
        inverse={{"id",p.at("id")},{"role",previous}};return true;
    }catch(const std::exception& exception){err=exception.what();return false;}
}

std::int64_t newTrackMonitorMode(const Payload& p) {
    return initialTrackMonitorMode(p.at("kind").get_ref<const std::string&>());
}
std::int64_t trackCreationMonitorMode(const OpContext& context,const Payload& p) {
    if (!context.replay) return newTrackMonitorMode(p);
    const auto& replay=*context.replay;
    if (replay.opType!="track.create" || replay.asInverse || !replay.hasInverse) return 0;
    std::string error;
    const auto inverse=decodeFromLog(replay.inverse,error);
    if (!inverse) throw std::runtime_error("cannot decode recorded track creation: "+error);
    if (!inverse->contains("monitorMode")) return 0; // Off, including before N67
    // N67 recorded Auto for audio, MIDI and instrument tracks. Use the recorded mode on redo.
    const auto& kind = p.at("kind").get_ref<const std::string&>();
    if (detail::signedInteger(inverse->at("id")) != detail::signedInteger(p.at("id")) ||
        inverse->at("monitorMode") != 2 || (kind != "audio" && kind != "midi" && kind != "instrument"))
        throw std::runtime_error("invalid recorded monitor mode for new track");
    return 2;
}

bool trackCreateApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        if(p.contains("contents")) {
            detail::restoreTrack(c.db,p.at("id").get<std::int64_t>(),p.at("contents"));
            return true;
        }
        // The id comes from the payload, never from SQLite (ADR-0021 §7.3):
        // undo a create, redo it, and the object must return with the SAME id
        // or every later op referencing it points at nothing.
        SQLite::Statement st(c.db,
            "INSERT INTO tracks(id, kind, name, parent_id, index_in_parent, monitor_mode) "
            "VALUES (?,?,?,?,?,?)");
        st.bind(1, p.at("id").get<std::int64_t>());
        st.bind(2, p.at("kind").get<std::string>());
        st.bind(3, p.value("name", std::string{}));
        if (p.contains("parent") && !p.at("parent").is_null())
            st.bind(4, p.at("parent").get<std::int64_t>());
        else
            st.bind(4);
        st.bind(5, p.value("index", std::int64_t{0}));
        st.bind(6, trackCreationMonitorMode(c,p));
        st.exec();

        // Every track needs a mixer strip; creating it here rather than in a
        // second op keeps "a track exists" and "it can be mixed" from being two
        // states one undo apart.
        SQLite::Statement ms(c.db, "INSERT OR IGNORE INTO mixer_strip(track_id) VALUES (?)");
        ms.bind(1, p.at("id").get<std::int64_t>());
        ms.exec();
        stepTrackColour(c.db, p.at("kind").get_ref<const std::string&>(), 1);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool trackCreateInverse(OpContext&, const Payload& p, Payload& inv, std::string& err) {
    if (!p.contains("id")) { err = "track.create payload has no id"; return false; }
    inv = Payload::object();
    inv["id"] = p.at("id");
    if (!p.contains("contents")) {
        const auto mode=newTrackMonitorMode(p);
        if (mode!=0) inv["monitorMode"]=mode;
    }
    return true;   // paired: track.delete
}

bool trackDeleteApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        if (c.replay && c.replay->asInverse && c.replay->opType == "track.create") {
            SQLite::Statement track(c.db, "SELECT kind FROM tracks WHERE id=?");
            track.bind(1, p.at("id").get<std::int64_t>());
            if (track.executeStep()) stepTrackColour(c.db, track.getColumn(0).getString(), -1);
        }
        detail::deleteTrack(c.db,p.at("id").get<std::int64_t>());
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool trackDeleteInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    // State capture (OPS.md §6.2/§6.3). Media is never captured -- deleting a
    // track unlinks media references, it does not delete audio -- so the inverse
    // of a 40-clip audio track is metadata, not gigabytes.
    try {
        SQLite::Statement st(c.db,
            "SELECT kind, name, parent_id, index_in_parent FROM tracks WHERE id = ?");
        st.bind(1, p.at("id").get<std::int64_t>());
        if (!st.executeStep()) { err = "no such track to capture"; return false; }
        inv = Payload::object();
        inv["id"] = p.at("id");
        inv["kind"] = st.getColumn(0).getString();
        inv["name"] = st.getColumn(1).getString();
        if (st.getColumn(2).isNull()) inv["parent"] = nullptr;
        else inv["parent"] = st.getColumn(2).getInt64();
        inv["index"] = st.getColumn(3).getInt64();
        inv["contents"] = detail::captureTrack(c.db,p.at("id").get<std::int64_t>());
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

constexpr const char* audioColumns[] = {"media_id","src_start_frames","src_len_frames",
    "warp_enabled","warp_mode","warp_markers","transpose_semis","formant_shift","reverse","channel_mode"};
std::string audioColumnList() {
    std::string names;
    for (const auto* name:audioColumns) {if(!names.empty())names+=',';names+=name;}
    return names;
}
void restoreClipAudio(SQLite::Database& db, std::int64_t clip, const Payload& row) {
    if(!row.is_object() || row.size()!=10)throw std::runtime_error("invalid captured audio row");
    SQLite::Statement q(db,"INSERT INTO audio_clips(clip_id,"+audioColumnList()+") VALUES(?,?,?,?,?,?,?,?,?,?,?)");
    q.bind(1,clip);
    int column=2;
    for(const auto* name:audioColumns) {
        const auto& value=row.at(name);
        if(std::string_view(name)=="warp_markers") {
            if(value.is_null())q.bind(column);
            else {
                if(!value.is_array())throw std::runtime_error("invalid captured warp markers");
                std::vector<unsigned char> bytes;
                for(const auto& b:value) {
                    if(!b.is_number_integer() || b.get<std::int64_t>()<0 || b.get<std::int64_t>()>255)
                        throw std::runtime_error("invalid captured warp byte");
                    bytes.push_back(b.get<unsigned char>());
                }
                if(bytes.size()>static_cast<std::size_t>(std::numeric_limits<int>::max()))throw std::runtime_error("warp markers too large");
                const unsigned char empty=0;
                q.bind(column,bytes.empty()?&empty:bytes.data(),static_cast<int>(bytes.size()));
            }
        } else if(std::string_view(name)=="warp_mode")q.bind(column,value.get<std::string>());
        else if(std::string_view(name)=="transpose_semis" || std::string_view(name)=="formant_shift")q.bind(column,value.get<double>());
        else {
            if(!value.is_number_integer())throw std::runtime_error("invalid captured audio integer");
            q.bind(column,value.get<std::int64_t>());
        }
        ++column;
    }
    q.exec();
}
bool keyEventCovers(SQLite::Database& db, std::int64_t position) {
    SQLite::Statement event(db, "SELECT 1 FROM key_map WHERE pos_ticks<=? LIMIT 1");
    event.bind(1, position);
    return event.executeStep();
}
bool clipCreateApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        if(p.contains("row")) {clip_edit::restoreDeleted(c,p);return true;}
        SQLite::Statement st(c.db,
            "INSERT INTO clips(id, track_id, kind, name, time_base, pos_ticks, "
            "length_ticks) VALUES (?,?,?,?,0,?,?)");
        st.bind(1, p.at("id").get<std::int64_t>());
        st.bind(2, p.at("track").get<std::int64_t>());
        st.bind(3, p.at("kind").get<std::string>());
        st.bind(4, p.value("name", std::string{}));
        st.bind(5, p.at("pos").get<std::int64_t>());
        st.bind(6, p.at("length").get<std::int64_t>());
        st.exec();
        // A local scale would mask both the inherited key and its tuning (ADR-0178).
        if (p.at("kind") == "midi" && c.db.tableExists("project_scale_mode") &&
            !keyEventCovers(c.db, p.at("pos").get<std::int64_t>())) {
            const auto chosen = songScale(c.db);
            const auto* scale = ui::findScale(chosen.at("scale").get_ref<const std::string&>());
            if (!scale)
                throw std::runtime_error("Unknown project scale");
            Payload value{{"root", chosen.at("root")}, {"scale", scale->id}, {"mask", scale->mask}};
            if (!chosen.at("enabled").get<bool>())
                value = Payload{{"remember", value}};
            value["id"] = p.at("id");
            if (!clip_properties::scale(c, value, err))
                return false;
        }
        if(p.contains("audio")) {
            if(p.at("kind")!="audio")throw std::runtime_error("captured audio needs an audio clip");
            restoreClipAudio(c.db,p.at("id").get<std::int64_t>(),p.at("audio"));
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool clipCreateInverse(OpContext&, const Payload& p, Payload& inv, std::string& err) {
    if (!p.contains("id")) { err = "clip.create payload has no id"; return false; }
    inv = Payload::object();
    inv["id"] = p.at("id");
    return true;
}

bool clipDeleteApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        auto image=clip_edit::captureDeleted(c,detail::signedInteger(p.at("id")));
        // Redo deletes what its recorded Undo puts back. A clip.delete logged
        // before a clip's own lanes (or the mappings that target it) were
        // captured has an inverse without them; its Redo leaves them, or the
        // next Undo could not restore them.
        if(c.replay && !c.replay->asInverse && c.replay->hasInverse &&
           (image.contains("owned_lanes") || image.contains("controller_maps"))) {
            std::string decodeError;const auto recorded=decodeFromLog(c.replay->inverse,decodeError);
            if(!recorded)throw std::runtime_error("cannot decode the recorded clip deletion: "+decodeError);
            for(const char* key:{"owned_lanes","controller_maps"})
                if(!recorded->contains(key))image.erase(key);
        }
        if (const auto slot = image.find("session_slot"); slot != image.end()) {
            if (image.contains("session_launch"))
                (void)detail::eraseRowKey(c.db, "clip_launch", {{"clip_id", p.at("id")}});
            const Payload key{{"track_id", slot->at("track_id")}, {"scene_id", slot->at("scene_id")}};
            (*slot)["clip_id"] = nullptr;
            detail::updateRowKey(c.db, "clip_slots", *slot, key);
        }
        edit::RowEdits deletion(c.db);clip_edit::deleteImage(deletion,image);
        return edit::applyRows(c,{{"changes",deletion.changes()}},err);
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool clipDeleteInverse(OpContext& c,const Payload& p,Payload& inv,std::string& err) {
    try {inv=clip_edit::captureDeleted(c,detail::signedInteger(p.at("id")));return true;}
    catch(const std::exception& exception){err=exception.what();return false;}
}

bool audioAttachApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        SQLite::Statement clip(c.db, "SELECT kind FROM clips WHERE id=?");
        clip.bind(1,p.at("id").get<std::int64_t>());
        if (!clip.executeStep() || clip.getColumn(0).getString() != "audio") { err="audio attachment needs an audio clip"; return false; }
        const auto frames=p.at("frames").get<std::int64_t>();
        if(frames<=0) { err="audio attachment needs positive frames"; return false; }
        SQLite::Statement mediaBounds(c.db,"SELECT frames FROM media_files WHERE id=?");
        mediaBounds.bind(1,p.at("media").get<std::int64_t>());
        if(!mediaBounds.executeStep() || (!mediaBounds.getColumn(0).isNull() && frames>mediaBounds.getColumn(0).getInt64())) {
            err="audio attachment exceeds its media or media is missing";return false;
        }
        SQLite::Statement q(c.db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(?,?,?)");
        q.bind(1,p.at("id").get<std::int64_t>()); q.bind(2,p.at("media").get<std::int64_t>());q.bind(3,frames);q.exec();return true;
    } catch(const std::exception& e){err=e.what();return false;}
}
bool audioDetachApply(OpContext& c, const Payload& p, std::string& err) {
    try { SQLite::Statement q(c.db,"DELETE FROM audio_clips WHERE clip_id=?");q.bind(1,p.at("id").get<std::int64_t>());
        if(q.exec()!=1){err="no audio attachment";return false;} return true;
    } catch(const std::exception& e){err=e.what();return false;}
}
bool audioDetachInverse(OpContext& c,const Payload& p,Payload& inv,std::string& err) {
    try {
        // Refuse lossy removal: this simple pair owns only untouched attachments.
        SQLite::Statement q(c.db,"SELECT media_id,src_len_frames FROM audio_clips WHERE clip_id=? AND src_start_frames=0 AND warp_enabled=0 AND warp_mode='none' AND warp_markers IS NULL AND transpose_semis=0 AND formant_shift=0 AND reverse=0 AND channel_mode=0");
        q.bind(1,p.at("id").get<std::int64_t>());
        if(!q.executeStep()){err="audio attachment has edits or is missing";return false;}
        inv={{"id",p.at("id")},{"media",q.getColumn(0).getInt64()},{"frames",q.getColumn(1).getInt64()}};return true;
    } catch(const std::exception& e){err=e.what();return false;}
}

Payload captureClipPlacement(SQLite::Database& db, std::int64_t id) {
    SQLite::Statement st(db, "SELECT id,track_id,lane_id,time_base,pos_ticks,pos_ns,"
                             "length_ticks,length_ns,fade_in_ticks,fade_out_ticks FROM clips WHERE id=?");
    st.bind(1, id);
    if (!st.executeStep()) throw std::runtime_error("no such clip");
    return detail::captureQueryRow(st);
}
std::optional<Payload> replayedClipPlacement(const OpContext& c) {
    if (!c.replay || !c.replay->hasInverse || c.replay->asInverse) return std::nullopt;
    std::string error;
    auto inverse = decodeFromLog(c.replay->inverse, error);
    if (!inverse) throw std::runtime_error("cannot decode clip placement inverse: " + error);
    return inverse;
}
std::optional<std::int64_t> captureResizeEnd(OpContext& c, const Payload& request, const Payload& before,
                                             const edit::TimeMap& time) {
    const bool linear = before.at("time_base") == 1;
    const auto start = detail::signedInteger(request.at("pos"));
    const auto position = detail::signedInteger(before.at(linear ? "pos_ns" : "pos_ticks"));
    if (start != (linear ? time.ticks(position) : position)) return std::nullopt;
    const auto limit = clip_edit::audioResizeLimit(c.store, detail::signedInteger(request.at("id")), time);
    if (!limit) return std::nullopt;
    const auto end = edit::addTime(start, detail::signedInteger(request.at("length")));
    return std::min(linear ? time.nanos(end) : end, limit->value);
}
// ADR-0255 d9: a direct move must not bypass a placement that would clear
// another clip. Keep the common empty destination cheap. For mixed clocks
// and all actual decisions, ask the same planner as an Arrangement drag.
void guardMoveOverlap(OpContext& c, const Payload& before, std::int64_t track,
                      std::int64_t tick, std::int64_t position, std::int64_t end) {
    if (end <= position) return;
    const bool linear = before.at("time_base") == 1;
    const auto id = detail::signedInteger(before.at("id"));
    std::optional<std::int64_t> lane;
    if (!before.at("lane_id").is_null()) lane = detail::signedInteger(before.at("lane_id"));
    SQLite::Statement candidate(c.db, linear
        ? "SELECT 1 FROM clips WHERE track_id=? AND lane_id IS ? AND id<>? AND "
          "(time_base=0 OR (length_ns>0 AND pos_ns<? AND pos_ns+length_ns>?)) LIMIT 1"
        : "SELECT 1 FROM clips WHERE track_id=? AND lane_id IS ? AND id<>? AND "
          "(time_base=1 OR (length_ticks>0 AND pos_ticks<? AND pos_ticks+length_ticks>?)) LIMIT 1");
    candidate.bind(1, track);
    if (lane) candidate.bind(2, *lane);
    else candidate.bind(2);
    candidate.bind(3, id);
    candidate.bind(4, end);
    candidate.bind(5, position);
    if (!candidate.executeStep()) return;

    const std::array moves{edit_plan::Move{id, {track, lane}, {0, tick}}};
    const auto plan = edit_plan::describe(edit_plan::prepareMove(c.store, moves, {}));
    if (!plan.ok) return;
    for (const auto& effect : plan.effects)
        if (effect.before && effect.before->id != id)
            throw std::runtime_error("move would cover clip " + std::to_string(effect.before->id) +
                                     ": use the placement planner");
}
bool clipPlacementApply(OpContext& c, const Payload& p, std::string& err, bool move) {
    try {
        const auto id = detail::signedInteger(p.at("id"));
        if (p.contains("_placement")) {
            const auto& saved = p.at("_placement");
            if (!c.replay || !c.replay->asInverse || saved.at("id") != id)
                throw std::runtime_error("invalid captured clip placement");
            detail::restoreRow(c.db, "clips", saved, "id");
            return true;
        }
        const auto start = detail::signedInteger(p.at(move ? "to" : "pos"));
        Payload values = {{"id", id}};
        if (move) {
            // Match the take-lane contract for both new and scalar replay operations.
            SQLite::Statement laneOwner(c.db,
                "SELECT 1 FROM clips c JOIN lanes l ON l.id=c.lane_id "
                "WHERE c.id=? AND (l.track_id<>c.track_id OR l.track_id<>?)");
            laneOwner.bind(1, id);
            laneOwner.bind(2, detail::signedInteger(p.at("track")));
            if (laneOwner.executeStep())
                throw std::runtime_error("detach a take-lane clip before moving it to another track");
        }
        const auto recorded = replayedClipPlacement(c);
        if (c.replay && (!recorded || !recorded->contains("_placement"))) {
            // Old logs deliberately reproduce the row effects they recorded.
            values["pos_ticks"] = start;
            values[move ? "track_id" : "length_ticks"] = p.at(move ? "track" : "length");
            detail::restoreRow(c.db, "clips", values, "id");
            return true;
        }
        const auto before = captureClipPlacement(c.db, id);
        const bool linear = before.at("time_base") == 1;
        std::optional<edit::TimeMap> time;
        if (linear || (!move && !c.replay)) time.emplace(c.db);
        auto position = linear ? time->nanos(start) : start;
        const auto* lengthKey = linear ? "length_ns" : "length_ticks";
        values[linear ? "pos_ns" : "pos_ticks"] = position;
        if (move) {
            const auto track = detail::signedInteger(p.at("track"));
            values["track_id"] = track;
            if (!before.at(lengthKey).is_null()) {
                const auto end = edit::addTime(position, detail::signedInteger(before.at(lengthKey)));
                // History replays the placement actually accepted at the time.
                if (!c.replay && !(p.contains("_keepOverlap") && p.at("_keepOverlap") == true))
                    guardMoveOverlap(c, before, track, start, position, end);
            }
        } else {
            const auto ticks = detail::signedInteger(p.at("length"));
            if (ticks < 0) throw std::runtime_error("clip length must be nonnegative");
            const auto endTick = edit::addTime(start, ticks);
            auto end = linear ? time->nanos(endTick) : endTick;
            std::optional<std::int64_t> capturedEnd;
            if (!c.replay) capturedEnd = captureResizeEnd(c, p, before, *time);
            else if (recorded->contains("_resize_end")) capturedEnd = detail::signedInteger(recorded->at("_resize_end"));
            if (capturedEnd) {
                // Keep the precise start of a linear clip while its right edge moves.
                position = detail::signedInteger(before.at(linear ? "pos_ns" : "pos_ticks"));
                values[linear ? "pos_ns" : "pos_ticks"] = position;
                end = std::max(position, *capturedEnd);
            }
            values[lengthKey] = end - position;
            // A legacy inverse without the fade columns cannot restore them on Undo.
            if (!recorded || recorded->at("_placement").contains("fade_in_ticks")) {
                const auto span = linear ? time->ticks(end) - time->ticks(position) : end - position;
                if (span < 0) throw std::runtime_error("clip resize has an invalid musical span");
                for (const char* fade : {"fade_in_ticks", "fade_out_ticks"}) {
                    const auto value = detail::signedInteger(before.at(fade));
                    if (value < 0) throw std::runtime_error("clip resize needs valid fades");
                    values[fade] = std::min(value, span);
                }
            }
        }
        detail::restoreRow(c.db, "clips", values, "id");
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool clipMoveApply(OpContext& c, const Payload& p, std::string& err) {
    return clipPlacementApply(c, p, err, true);
}
bool clipResizeApply(OpContext& c, const Payload& p, std::string& err) {
    return clipPlacementApply(c, p, err, false);
}
bool clipPlacementInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto id = detail::signedInteger(p.at("id"));
        inv = {{"id", id}, {"_placement", captureClipPlacement(c.db, id)}};
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool clipResizeInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    if (!clipPlacementInverse(c, p, inv, err)) return false;
    try {
        // Redo uses the exact new endpoint even if the source goes offline later.
        if (const auto end = captureResizeEnd(c, p, inv.at("_placement"), edit::TimeMap(c.db)))
            inv["_resize_end"] = *end;
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// The five historical note entry points delegate to the checked full-stride
// note-diff kernel. Their descriptor names and inverse pairs below remain stable
// because History resolves old journal inverses through the current catalogue.

// --- tempo and signature ------------------------------------------------------

// A musical Arrangement start follows the tempo map, while Warp-off material
// retains its authored duration. The source window can extend beyond a trim.
Payload captureUnwarpedTempoLengths(SQLite::Database& db, const Payload& p, bool insert) {
    SQLite::Statement clips(db, "SELECT c.id,c.pos_ticks,c.length_ticks FROM clips c "
        "JOIN audio_clips a ON a.clip_id=c.id "
        "WHERE c.time_base=0 AND c.loop_enabled=0 AND a.warp_enabled=0 "
        "AND c.pos_ticks>=0 AND c.length_ticks>0" + engine::excludeSlotClips(db, "c.id") + " ORDER BY c.id");
    Payload lengths = Payload::array();
    if (!clips.executeStep()) return lengths;

    engine::TempoMap before, after;
    const auto position = detail::signedInteger(p.at("pos"));
    SQLite::Statement points(db, "SELECT pos_ticks,bpm,curve,tension FROM tempo_map ORDER BY pos_ticks,id");
    while (points.executeStep()) {
        const engine::TempoEvent event{points.getColumn(0).getInt64(), points.getColumn(1).getDouble(),
                                       points.getColumn(2).getInt(), points.getColumn(3).getDouble()};
        before.events.push_back(event);
        if (event.posTicks != position) after.events.push_back(event);
    }
    if (insert) {
        const auto at = std::ranges::lower_bound(after.events, position, {}, &engine::TempoEvent::posTicks);
        after.events.insert(at, engine::TempoEvent{position, p.at("bpm").get<double>(), p.value("curve", 0),
                                                   p.value("tension", 0.)});
    }
    for (auto* map : {&before, &after}) {
        const double leadBpm = map->events.empty() ? 120.0 : map->events.front().bpm;
        if (map->events.empty() || map->events.front().posTicks > 0)
            map->events.insert(map->events.begin(), {0,leadBpm,0});
    }

    do {
        const auto start = clips.getColumn(1).getInt64();
        const auto oldLength = clips.getColumn(2).getInt64();
        const double duration = before.ticksToSeconds(edit::addTime(start, oldLength)) - before.ticksToSeconds(start);
        const double target = after.ticksToSeconds(start) + duration;
        if (!std::isfinite(target)) throw std::runtime_error("unwarped clip duration exceeds the tempo map");
        auto end = after.secondsToTicks(target);
        if (end < std::numeric_limits<std::int64_t>::max() &&
            target - after.ticksToSeconds(end) > after.ticksToSeconds(end + 1) - target)
            ++end;
        const auto newLength = std::max<std::int64_t>(1, end - start);
        if (newLength != oldLength)
            lengths.push_back({{"id", clips.getColumn(0).getInt64()}, {"before", oldLength}, {"after", newLength}});
    } while (clips.executeStep());
    return lengths;
}

Payload unwarpedTempoLengths(OpContext& c, const Payload& p, bool insert) {
    if (!c.replay) return captureUnwarpedTempoLengths(c.db, p, insert);
    if (c.replay->asInverse) return p.value("_unwarpedLengths", Payload::array());
    if (!c.replay->hasInverse) return Payload::array();
    std::string error;
    const auto inverse = decodeFromLog(c.replay->inverse, error);
    if (!inverse) throw std::runtime_error("cannot decode recorded tempo inverse: " + error);
    // A historical tempo op did not change any clip rows.
    return inverse->value("_unwarpedLengths", Payload::array());
}

void applyUnwarpedTempoLengths(OpContext& c, const Payload& lengths) {
    if (lengths.empty()) return;
    const char* key = c.replay && c.replay->asInverse ? "before" : "after";
    SQLite::Statement update(c.db, "UPDATE clips SET length_ticks=? WHERE id=?");
    for (const auto& length : lengths) {
        update.bind(1, detail::signedInteger(length.at(key)));
        update.bind(2, detail::signedInteger(length.at("id")));
        if (update.exec() != 1) throw std::runtime_error("unwarped clip is missing from tempo edit");
        update.reset();
    }
}

bool tempoInsertApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto unwarped = unwarpedTempoLengths(c, p, true);
        const bool explicitId = p.contains("id");
        const bool explicitTension = p.contains("tension");
        std::string columns = "pos_ticks,bpm,curve", slots = "?,?,?";
        if (explicitId) { columns += ",id"; slots += ",?"; }
        if (explicitTension) { columns += ",tension"; slots += ",?"; }
        SQLite::Statement st(c.db, "INSERT INTO tempo_map(" + columns + ") VALUES(" + slots + ")");
        st.bind(1, p.at("pos").get<std::int64_t>());
        st.bind(2, p.at("bpm").get<double>());
        st.bind(3, p.value("curve", std::int64_t{0}));
        int parameter = 3;
        if (explicitId) st.bind(++parameter, p.at("id").get<std::int64_t>());
        if (explicitTension) st.bind(++parameter, p.at("tension").get<double>());
        st.exec();
        applyUnwarpedTempoLengths(c, unwarped);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool tempoInsertInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        inv = {{"pos", p.at("pos")}};
        if (auto unwarped = captureUnwarpedTempoLengths(c.db, p, true); !unwarped.empty())
            inv["_unwarpedLengths"] = std::move(unwarped);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool tempoRemoveApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto unwarped = unwarpedTempoLengths(c, p, false);
        SQLite::Statement st(c.db, "DELETE FROM tempo_map WHERE pos_ticks = ?");
        st.bind(1, p.at("pos").get<std::int64_t>());
        if (st.exec() == 0) { err = "no tempo event at that position"; return false; }
        applyUnwarpedTempoLengths(c, unwarped);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool tempoRemoveInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        SQLite::Statement st(c.db, "SELECT bpm, curve, id, tension FROM tempo_map WHERE pos_ticks = ?");
        st.bind(1, p.at("pos").get<std::int64_t>());
        if (!st.executeStep()) { err = "no tempo event to capture"; return false; }
        inv = Payload::object();
        inv["pos"] = p.at("pos");
        inv["bpm"] = st.getColumn(0).getDouble();
        inv["curve"] = st.getColumn(1).getInt64();
        inv["id"] = st.getColumn(2).getInt64();
        inv["tension"] = st.getColumn(3).getDouble();
        if (auto unwarped = captureUnwarpedTempoLengths(c.db, p, false); !unwarped.empty())
            inv["_unwarpedLengths"] = std::move(unwarped);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool sigInsertApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        SQLite::Statement st(c.db,
            "INSERT INTO time_signature_map(pos_ticks, numerator, denominator, id) "
            "VALUES (?,?,?,?)");
        st.bind(1, p.at("pos").get<std::int64_t>());
        st.bind(2, p.at("num").get<std::int64_t>());
        st.bind(3, p.at("den").get<std::int64_t>());
        // An earlier time edit may still refer to this row by id (DF-E107).
        // Ordinary inserts and older inverses keep SQLite's automatic id.
        if (c.replay && c.replay->asInverse && p.contains("id"))
            st.bind(4, detail::signedInteger(p.at("id")));
        else
            st.bind(4);
        st.exec();
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool sigInsertInverse(OpContext&, const Payload& p, Payload& inv, std::string& err) {
    if (!p.contains("pos")) { err = "signature event needs a position"; return false; }
    inv = Payload::object();
    inv["pos"] = p.at("pos");
    return true;
}
bool sigRemoveApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        SQLite::Statement st(c.db, "DELETE FROM time_signature_map WHERE pos_ticks = ?");
        st.bind(1, p.at("pos").get<std::int64_t>());
        if (st.exec() == 0) { err = "no signature at that position"; return false; }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool sigRemoveInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        SQLite::Statement st(c.db,
            "SELECT numerator, denominator, id FROM time_signature_map WHERE pos_ticks = ?");
        st.bind(1, p.at("pos").get<std::int64_t>());
        if (!st.executeStep()) { err = "no signature to capture"; return false; }
        inv = Payload::object();
        inv["pos"] = p.at("pos");
        inv["num"] = st.getColumn(0).getInt64();
        inv["den"] = st.getColumn(1).getInt64();
        inv["id"] = st.getColumn(2).getInt64();
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// --- routing ------------------------------------------------------------------

std::optional<Payload> recordedRoutingInverse(const OpContext& c, std::string_view op) {
    if (!c.replay || c.replay->opType != op) return std::nullopt;
    if (!c.replay->hasInverse) throw std::runtime_error("routing replay needs its recorded inverse");
    std::string error;
    auto inverse = decodeFromLog(c.replay->inverse, error);
    if (!inverse) throw std::runtime_error("cannot decode recorded routing inverse: " + error);
    return inverse;
}

bool hasMidiDestination(SQLite::Database& db, std::int64_t source) {
    if (!db.tableExists("midi_track_outputs")) return false;
    SQLite::Statement route(db, "SELECT 1 FROM midi_track_outputs WHERE track_id=?");
    route.bind(1, source);
    return route.executeStep();
}

// The strip switches to Audio To once an instrument owns the MIDI stream.
// Keep previously recorded operations replayable.
void requireMidiSender(OpContext& c, std::int64_t source) {
    if (c.replay) return;
    SQLite::Statement instrument(c.db,
        "WITH RECURSIVE chains(id) AS (SELECT id FROM device_chains WHERE track_id=? UNION "
        "SELECT child.id FROM chains JOIN devices parent ON parent.chain_id=chains.id "
        "JOIN device_chains child ON child.parent_device_id=parent.id) "
        "SELECT 1 FROM chains JOIN devices d ON d.chain_id=chains.id "
        "LEFT JOIN plugin_refs r ON r.id=d.plugin_ref_id "
        "WHERE d.rack_kind IN ('instrument','drum') OR r.subtype='instrument' LIMIT 1");
    instrument.bind(1, source);
    if (instrument.executeStep())
        throw std::runtime_error("A track with an instrument cannot send MIDI. Use Audio To instead.");
}

bool setMidiTrackOutput(OpContext& c, const Payload& p, std::string& error) {
    try {
        if (!c.db.tableExists("midi_track_outputs"))
            throw std::runtime_error("Sending MIDI to another track requires song format 1.47.");
        const auto source = detail::signedInteger(p.at("id"));
        if (p.contains("destination") != p.contains("channel"))
            throw std::runtime_error("Choose a MIDI destination and channel together.");
        if (!p.contains("destination")) {
            SQLite::Statement clear(c.db, "DELETE FROM midi_track_outputs WHERE track_id=?");
            clear.bind(1, source);
            clear.exec();
            return true;
        }
        const auto target = detail::signedInteger(p.at("destination"));
        const auto channel = detail::signedInteger(p.at("channel"));
        SQLite::Statement endpoints(c.db,
            "SELECT count(*) FROM tracks WHERE id IN (?,?) AND kind IN ('midi','instrument')");
        endpoints.bind(1, source);
        endpoints.bind(2, target);
        if (source <= 0 || target <= 0 || !endpoints.executeStep() || endpoints.getColumn(0).getInt() != 2)
            throw std::runtime_error("Choose two different MIDI tracks.");
        if (channel < 1 || channel > 16)
            throw std::runtime_error("Choose a MIDI channel from 1 to 16.");
        requireMidiSender(c, source);
        SQLite::Statement write(c.db,
            "INSERT INTO midi_track_outputs(track_id,destination_track_id,channel) VALUES(?,?,?) "
            "ON CONFLICT(track_id) DO UPDATE SET destination_track_id=excluded.destination_track_id,channel=excluded.channel");
        write.bind(1, source);
        write.bind(2, target);
        write.bind(3, channel);
        write.exec();
        if (!c.replay) {
            const auto model = rows::readModel(c.store);
            for (const auto& route : model.routing)
                if (route.enabled && route.srcId == source && route.midiOutput)
                    throw std::runtime_error("Disconnect the hardware MIDI output first.");
            if (engine::planGraph(model).cycle)
                throw std::runtime_error("This MIDI destination would create a feedback loop.");
        }
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

bool inverseMidiTrackOutput(OpContext& c, const Payload& p, Payload& inverse, std::string& error) {
    try {
        if (!c.db.tableExists("midi_track_outputs"))
            throw std::runtime_error("Sending MIDI to another track requires song format 1.47.");
        const auto source = detail::signedInteger(p.at("id"));
        inverse = {{"id", source}};
        SQLite::Statement row(c.db, "SELECT destination_track_id,channel FROM midi_track_outputs WHERE track_id=?");
        row.bind(1, source);
        if (row.executeStep()) {
            inverse["destination"] = row.getColumn(0).getInt64();
            inverse["channel"] = row.getColumn(1).getInt();
        }
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

bool routingConnectApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const bool midiOutput = p.contains("midiPort") || p.contains("midiChannel");
        const bool mpe = p.contains("mpeZone") || p.contains("mpeMembers");
        if (mpe) {
            if (!midiOutput || !p.contains("mpeZone") || !p.contains("mpeMembers"))
                throw std::runtime_error("an MPE output needs both its zone and its member channel count");
            if (!rows::midiMpeRoutingAvailable(c.store))
                throw std::runtime_error("MPE hardware routing requires project format 1.28");
            const auto zone = p.at("mpeZone").get<std::string>();
            const auto members = detail::signedInteger(p.at("mpeMembers"));
            if ((zone != "lower" && zone != "upper") || members < 1 || members > 15)
                throw std::runtime_error("an MPE output needs a lower or upper zone and 1 to 15 members");
        }
        if (midiOutput) {
            if (p.at("kind") != "main" || p.at("srcKind") != "track" || p.at("dstKind") != "hw_out" ||
                p.at("dst") != 0 || p.contains("row"))
                throw std::runtime_error("a MIDI hardware output needs a track-to-hardware route");
            const auto port = p.at("midiPort").get<std::string>();
            const auto channel = detail::signedInteger(p.at("midiChannel"));
            if (!port.starts_with("out:") || port.size() <= 4 || port.size() > 4096 || channel < 1 || channel > 16)
                throw std::runtime_error("a MIDI output needs a port and a channel from 1 to 16");
            SQLite::Statement track(c.db, "SELECT 1 FROM tracks WHERE id=? AND kind IN ('midi','instrument')");
            track.bind(1, p.at("src").get<std::int64_t>());
            if (!track.executeStep()) throw std::runtime_error("track cannot route MIDI to hardware");
            requireMidiSender(c, detail::signedInteger(p.at("src")));
            if (!c.replay && hasMidiDestination(c.db, detail::signedInteger(p.at("src"))))
                throw std::runtime_error("Disconnect the MIDI track destination first.");
        }
        const bool newTrackMain = !c.replay && p.at("kind") == "main" &&
                                  p.at("srcKind") == "track" && p.at("dstKind") == "track";
        if (!c.replay && p.at("kind") == "send" && p.at("srcKind") == "track")
            requireNewSendSourceTrack(c.db, detail::signedInteger(p.at("src")));
        if (p.at("kind") == "send" && p.at("srcKind") == "track" && p.at("dstKind") == "track" &&
            !allowedSendToGroupedReturn(c.db, p.at("src").get<std::int64_t>(), p.at("dst").get<std::int64_t>())) {
            err = "the source must be inside the group that owns this return";
            return false;
        }
        if (p.at("kind") == "main" && p.at("srcKind") == "track") {
            SQLite::Statement group(c.db,
                "SELECT g.id FROM tracks r JOIN tracks g ON g.id=r.parent_id "
                "WHERE r.id=? AND r.kind='return' AND g.kind='group'");
            group.bind(1, p.at("src").get<std::int64_t>());
            if (group.executeStep() &&
                (p.at("dstKind") != "track" || group.getColumn(0).getInt64() != p.at("dst").get<std::int64_t>())) {
                err = "a grouped return's main output goes to its group";
                return false;
            }
        }
        if (p.contains("routingContents") &&
            (!c.replay || !c.replay->asInverse || c.replay->opType != "routing.disconnect" ||
             !p.contains("row") || p.contains("sendTapRow") || p.contains("keyTap")))
            throw std::runtime_error("routing contents require a disconnect inverse");
        if(p.contains("row")) {
            const auto& row=p.at("row");
            const auto id = detail::signedInteger(p.at("id"));
            if (detail::signedInteger(row.at("id")) != id || row.at("src_kind") != p.at("srcKind") ||
                detail::signedInteger(row.at("src_id")) != detail::signedInteger(p.at("src")) ||
                row.at("dst_kind") != p.at("dstKind") ||
                detail::signedInteger(row.at("dst_id")) != detail::signedInteger(p.at("dst")) ||
                row.at("kind") != p.at("kind"))
                throw std::runtime_error("captured routing row differs from the declared route");
            if (!c.replay && p.at("kind") == "main" && p.at("srcKind") == "track" &&
                p.at("dstKind") == "hw_out" && p.at("dst") == 0 && row.contains("channel_map") &&
                row.at("channel_map").is_binary()) {
                const auto& bytes = row.at("channel_map").get_binary();
                if (rows::decodeMidiOutput(std::as_bytes(std::span(bytes.data(), bytes.size()))))
                    requireMidiSender(c, detail::signedInteger(p.at("src")));
            }
            if (newTrackMain && (!row.contains("enabled") || detail::signedInteger(row.at("enabled")) != 0) &&
                otherMainOutput(c.db, detail::signedInteger(row.at("src_id")), id))
                throw std::runtime_error("track already has an enabled main output");
            if (p.contains("sendTapRow") && (row.at("kind") != "send" ||
                detail::signedInteger(p.at("sendTapRow").at("routing_id")) != id))
                throw std::runtime_error("captured send tap belongs to another route");
            if (p.contains("routingContents")) {
                detail::restoreRouting(c.db, row, p.at("routingContents"));
            } else {
                detail::restoreRow(c.db, "routing", row);
                if (p.contains("sendTapRow"))
                    detail::restoreRow(c.db, "routing_send_taps", p.at("sendTapRow"));
                if (p.contains("keyTap"))
                    writeRoutingKeyTap(c.db, id, p.at("keyTap"));
            }
            return true;
        }
        if (newTrackMain &&
            otherMainOutput(c.db, detail::signedInteger(p.at("src")), detail::signedInteger(p.at("id"))))
            throw std::runtime_error("track already has an enabled main output");
        bool pre=false;
        if(p.at("kind")=="send" && p.at("dstKind")=="track")
            if(const auto choice=explicitReturnSendTap(c.db,p.at("dst").get<std::int64_t>()))pre=*choice;

        SQLite::Statement st(c.db,
            "INSERT INTO routing(id, src_kind, src_id, dst_kind, dst_id, kind, pre_fader, channel_map) "
            "VALUES (?,?,?,?,?,?,?,?)");
        st.bind(1, p.at("id").get<std::int64_t>());
        st.bind(2, p.at("srcKind").get<std::string>());
        st.bind(3, p.at("src").get<std::int64_t>());
        st.bind(4, p.at("dstKind").get<std::string>());
        st.bind(5, p.at("dst").get<std::int64_t>());
        st.bind(6, p.at("kind").get<std::string>());
        st.bind(7,pre?1:0);
        if (midiOutput) {
            Payload channelMap{{"midiPort", p.at("midiPort")}, {"midiChannel", p.at("midiChannel")}};
            if (mpe) {
                channelMap["mpeZone"] = p.at("mpeZone");
                channelMap["mpeMembers"] = p.at("mpeMembers");
            }
            const auto mapping = encodePayload(channelMap);
            st.bind(8, mapping.data(), static_cast<int>(mapping.size()));
        } else {
            st.bind(8);
        }
        st.exec();
        if(p.at("kind")=="sidechain" && p.at("dstKind")=="device")
            writeRoutingKeyTap(c.db,p.at("id").get<std::int64_t>(),p.value("keyTap",Payload{}));
        else if(p.contains("keyTap"))throw std::runtime_error("keyTap needs a device sidechain");
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool routingConnectInverse(OpContext&, const Payload& p, Payload& inv, std::string& err) {
    if (!p.contains("id")) { err = "routing.connect needs an id"; return false; }
    inv = Payload::object();
    inv["id"] = p.at("id");
    return true;
}
bool routingDisconnectApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        const auto recorded = recordedRoutingInverse(c, "routing.disconnect");
        if (!c.replay || (recorded && recorded->contains("routingContents"))) {
            if (recorded && detail::captureRouting(c.db, std::span{&id, 1}).front() !=
                            recorded->at("routingContents"))
                throw std::runtime_error("recorded disconnect no longer matches its routing contents");
            detail::deleteRouting(c.db, std::span{&id, 1});
            return true;
        }
        // Old log packets own only the row. Undo of a plain connect also
        // removes only what that connect created.
        SQLite::Statement st(c.db, "DELETE FROM routing WHERE id = ?");
        st.bind(1, id);
        if (st.exec() == 0) { err = "no such connection"; return false; }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool routingDisconnectInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        SQLite::Statement st(c.db,
            "SELECT src_kind, src_id, dst_kind, dst_id, kind FROM routing WHERE id = ?");
        st.bind(1, p.at("id").get<std::int64_t>());
        if (!st.executeStep()) { err = "no such connection to capture"; return false; }
        inv = Payload::object();
        inv["id"] = p.at("id");
        inv["srcKind"] = st.getColumn(0).getString();
        inv["src"] = st.getColumn(1).getInt64();
        inv["dstKind"] = st.getColumn(2).getString();
        inv["dst"] = st.getColumn(3).getInt64();
        inv["kind"] = st.getColumn(4).getString();
        inv["row"] = *detail::captureRow(c.db,"routing","id",p.at("id").get<std::int64_t>());
        const auto id = detail::signedInteger(p.at("id"));
        inv["routingContents"] = std::move(detail::captureRouting(c.db, std::span{&id, 1}).front());
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// --- remarks (ADR-0131, OPS.md 9.12) ------------------------------------------
//
// The time a remark was written is in the payload (`created`), never read from
// a clock here: replayed a year later the row must come back identical (OPS.md
// 7.2). Likewise `author` is the payload's, not the submitting actor's -- a
// handler cannot see who submitted it, and must not (the replay corpus runs one
// log under two actors and demands the same project).

// SC-367. Only these four fixed owner columns can be used for Info Text.
std::string infoOwner(SQLite::Database& db, const std::string& kind, std::int64_t id) {
    if (!db.tableExists("object_info"))
        throw std::runtime_error("Info Text requires project format 1.41");
    const char* source = kind == "track" ? "tracks" : kind == "clip" ? "clips" :
                         kind == "device" ? "devices" : kind == "chain" ? "device_chains" : nullptr;
    if (!source)
        throw std::runtime_error("Unknown Info Text owner");
    SQLite::Statement owner(db, std::string("SELECT 1 FROM ") + source + " WHERE id=?" +
        (kind == "chain" ? " AND parent_device_id IN (SELECT id FROM devices WHERE is_rack=1)" : ""));
    owner.bind(1, id);
    if (!owner.executeStep())
        throw std::runtime_error("No such Info Text owner");
    return kind + "_id";
}

bool infoSetApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto kind = p.at("kind").get<std::string>();
        const auto id = p.at("id").get<std::int64_t>();
        const auto column = infoOwner(c.db, kind, id);
        const auto text = p.at("text").get<std::string>();
        if (text.empty()) {
            SQLite::Statement remove(c.db, "DELETE FROM object_info WHERE " + column + "=?");
            remove.bind(1, id);
            remove.exec();
        } else {
            SQLite::Statement put(c.db, "INSERT INTO object_info(id,kind," + column +
                ",text) VALUES(?,?,?,?) ON CONFLICT(" + column + ") DO UPDATE SET text=excluded.text");
            if (p.contains("_row")) put.bind(1, p.at("_row").get<std::int64_t>());
            else put.bind(1);
            put.bind(2, kind);
            put.bind(3, id);
            put.bind(4, text);
            put.exec();
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool infoSetInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        const auto column = infoOwner(c.db, p.at("kind").get<std::string>(), id);
        SQLite::Statement old(c.db, "SELECT id,text FROM object_info WHERE " + column + "=?");
        old.bind(1, id);
        inv = {{"kind", p.at("kind")}, {"id", id}, {"text", ""}};
        if (old.executeStep()) {
            inv["text"] = old.getColumn(1).getString();
            if (p.at("text") == "") inv["_row"] = old.getColumn(0).getInt64();
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool remarkAddApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        SQLite::Statement st(c.db,
            "INSERT INTO remarks(id, target_kind, target_id, param_id, author, "
            "actor_detail, text, created_utc, resolved) VALUES (?,?,?,?,?,?,?,?,?)");
        st.bind(1, p.at("id").get<std::int64_t>());
        st.bind(2, p.at("kind").get<std::string>());
        st.bind(3, p.at("target").get<std::int64_t>());
        if (p.contains("param") && !p.at("param").is_null())
            st.bind(4, p.at("param").get<std::string>());
        else
            st.bind(4);
        st.bind(5, p.at("author").get<std::string>());
        st.bind(6, p.value("detail", std::string{}));
        st.bind(7, p.at("text").get<std::string>());
        st.bind(8, p.at("created").get<std::int64_t>());
        st.bind(9, p.value("resolved", false) ? 1 : 0);
        st.exec();
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool remarkAddInverse(OpContext&, const Payload& p, Payload& inv, std::string& err) {
    if (!p.contains("id")) { err = "remark.add payload has no id"; return false; }
    inv = Payload::object();
    inv["id"] = p.at("id");
    return true;   // paired: remark.remove
}

bool remarkRemoveApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        SQLite::Statement st(c.db, "DELETE FROM remarks WHERE id = ?");
        st.bind(1, p.at("id").get<std::int64_t>());
        if (st.exec() == 0) { err = "no such remark"; return false; }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool remarkRemoveInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    // State capture: every column, so the remark.add that undoes this puts back
    // the same row -- author, time and resolved flag included.
    try {
        SQLite::Statement st(c.db,
            "SELECT target_kind, target_id, param_id, author, actor_detail, text, "
            "created_utc, resolved FROM remarks WHERE id = ?");
        st.bind(1, p.at("id").get<std::int64_t>());
        if (!st.executeStep()) { err = "no such remark to capture"; return false; }
        inv = Payload::object();
        inv["id"] = p.at("id");
        inv["kind"] = st.getColumn(0).getString();
        inv["target"] = st.getColumn(1).getInt64();
        if (st.getColumn(2).isNull()) inv["param"] = nullptr;
        else inv["param"] = st.getColumn(2).getString();
        inv["author"] = st.getColumn(3).getString();
        inv["detail"] = st.getColumn(4).getString();
        inv["text"] = st.getColumn(5).getString();
        inv["created"] = st.getColumn(6).getInt64();
        inv["resolved"] = st.getColumn(7).getInt() != 0;
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool remarkEditApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        SQLite::Statement st(c.db, "UPDATE remarks SET text = ? WHERE id = ?");
        st.bind(1, p.at("text").get<std::string>());
        st.bind(2, p.at("id").get<std::int64_t>());
        if (st.exec() == 0) { err = "no such remark"; return false; }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool remarkEditInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        SQLite::Statement st(c.db, "SELECT text FROM remarks WHERE id = ?");
        st.bind(1, p.at("id").get<std::int64_t>());
        if (!st.executeStep()) { err = "no such remark"; return false; }
        inv = Payload::object();
        inv["id"] = p.at("id");
        inv["text"] = st.getColumn(0).getString();
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool remarkResolveApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        SQLite::Statement st(c.db, "UPDATE remarks SET resolved = ? WHERE id = ?");
        st.bind(1, p.at("resolved").get<bool>() ? 1 : 0);
        st.bind(2, p.at("id").get<std::int64_t>());
        if (st.exec() == 0) { err = "no such remark"; return false; }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}
bool remarkResolveInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        SQLite::Statement st(c.db, "SELECT resolved FROM remarks WHERE id = ?");
        st.bind(1, p.at("id").get<std::int64_t>());
        if (!st.executeStep()) { err = "no such remark"; return false; }
        inv = Payload::object();
        inv["id"] = p.at("id");
        inv["resolved"] = st.getColumn(0).getInt() != 0;
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// --- transport: the first real ephemeral ops ----------------------------------
//
// Play/stop/seek/record remain driver commands, with no undo (ADR-0027).
// Transport switches and click materialise saved performance state in session_state. They still go through the registry -- same
// validation, same scopes, same attribution -- and still get a log row tagged
// `ephemeral`, so "what did the agent do at 14:32" stays answerable while Ctrl-Z
// lands on the last real edit.

bool transportNoop(OpContext&, const Payload&, std::string&) { return true; }

void writeTransportState(SQLite::Database &db, const char *key, const std::string &value) {
    SQLite::Statement set(db, "INSERT INTO session_state(key,value) VALUES(?,?) "
                              "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    set.bind(1, key);
    set.bind(2, value);
    set.exec();
}

std::optional<std::string> storedLoopRange(SQLite::Database &db) {
    SQLite::Statement read(db, "SELECT value FROM session_state WHERE key='transport.loop'");
    if (read.executeStep()) return read.getColumn(0).getString();
    return std::nullopt;
}
void eraseLoopExtension(SQLite::Database &db) {
    SQLite::Statement erase(
        db, "DELETE FROM extensions WHERE ns=? AND key=? AND scope_kind='project' AND scope_id IS NULL");
    erase.bind(1, arranger_loop::kNamespace);
    erase.bind(2, arranger_loop::kKey);
    erase.exec();
}
bool transportSetting(OpContext& c,const Payload& p,std::string& error,bool loop) {
    try {
        Payload value;
        if(loop) {
            if (!p.contains("start") && !p.contains("end")) {
                if (const auto existing = storedLoopRange(c.db)) {
                    auto parsed = json_reader::parseOrDiscard(*existing);
                    if (parsed.is_object() && parsed.contains("start") && parsed.contains("end")) {
                        const auto start = detail::signedInteger(parsed.at("start"));
                        const auto end = detail::signedInteger(parsed.at("end"));
                        if (start >= 0 && end > start) {
                            parsed["on"] = p.at("on");
                            writeTransportState(c.db, "transport.loopEnabled", p.at("on").dump());
                            writeTransportState(c.db, "transport.loop", parsed.dump());
                            return true;
                        }
                    }
                }
            }
            const auto previous=readTransportSettings(c.store);
            const auto start=p.value("start",previous.loopStartTicks),end=p.value("end",previous.loopEndTicks);
            if(start<0 || end<=start){error="loop requires nonnegative start and end after start";return false;}
            value={{"on",p.at("on")},{"start",start},{"end",end}};
            // Legacy callers still control the switch, now independently of restoring the brace row.
            writeTransportState(c.db, "transport.loopEnabled", p.at("on").dump());
        }else value=p.at("on");
        writeTransportState(c.db, loop ? "transport.loop" : "transport.metronome", value.dump());
        return true;
    }catch(const std::exception& e){error=e.what();return false;}
}
bool transportLoopEnabled(OpContext &c, const Payload &p, std::string &error) {
    try {
        writeTransportState(c.db, "transport.loopEnabled", p.at("on").dump());
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}
bool transportLoopRange(OpContext &c, const Payload &p, std::string &error) {
    try {
        if (c.replay && c.replay->asInverse) {
            if (const auto ext = p.find("ext_row"); ext != p.end()) {
                eraseLoopExtension(c.db);
                if (!ext->is_null()) {
                    if (!arranger_loop::parseLoopData(*ext))
                        throw std::runtime_error("captured loop extension row is invalid");
                    detail::restoreRow(c.db, "extensions", *ext);
                }
                return true;
            }
            const auto &row = p.at("row");
            if (row.is_null())
                c.db.exec("DELETE FROM session_state WHERE key='transport.loop'");
            else
                writeTransportState(c.db, "transport.loop", row.get<std::string>());
            return true;
        }
        const auto start = detail::signedInteger(p.at("start")), end = detail::signedInteger(p.at("end"));
        if (start < 0 || end <= start) {
            error = "loop requires nonnegative start and end after start";
            return false;
        }
        const auto existing = arranger_loop::loopRow(c.db);
        auto region = existing ? arranger_loop::parseLoopData(*existing).value_or(Payload::object()) : Payload::object();
        region["start"] = start;
        region["end"] = end;
        const auto text = region.dump();
        if (existing) {
            SQLite::Statement update(c.db, "UPDATE extensions SET data=? WHERE id=?");
            update.bind(1, static_cast<const void *>(text.data()), static_cast<int>(text.size()));
            update.bind(2, detail::signedInteger(existing->at("id")));
            update.exec();
        } else {
            SQLite::Statement insert(
                c.db, "INSERT INTO extensions(ns,key,scope_kind,scope_id,criticality,min_reader,mime,data) "
                      "VALUES(?,?,'project',NULL,'advisory',0,'application/json',?)");
            insert.bind(1, arranger_loop::kNamespace);
            insert.bind(2, arranger_loop::kKey);
            insert.bind(3, static_cast<const void *>(text.data()), static_cast<int>(text.size()));
            insert.exec();
        }
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}
bool transportLoopRangeInverse(OpContext &c, const Payload &, Payload &inverse, std::string &error) {
    try {
        const auto row = arranger_loop::loopRow(c.db);
        inverse = {{"ext_row", row ? *row : Payload{}}};
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}
bool transportMetronomeOptions(OpContext &c, const Payload &p, std::string &error) {
    if (p.empty()) {
        error = "Choose a metronome option to change";
        return false;
    }
    const auto options = readTransportSettings(c.store).metronomeOptions;
    const auto sound = p.value("sound", static_cast<std::int64_t>(options.sound));
    if (sound < 0 || sound > static_cast<std::int64_t>(MetronomeSound::Click)) {
        error = "Choose a supported metronome sound";
        return false;
    }
    const auto levelDb = p.value("levelDb", options.levelDb);
    if (!validMetronomeLevelDb(levelDb)) {
        error = "Metronome level must be between -70 and +12 dB";
        return false;
    }
    auto previous = options.rhythm;
    if (const auto eighth = p.find("eighthNotes"); eighth != p.end())
        previous = eighth->get<bool>() ? MetronomeRhythm::Eighth : MetronomeRhythm::Auto;
    const auto rhythm = p.value("rhythm", static_cast<std::int64_t>(previous));
    if (rhythm < 0 || rhythm > static_cast<std::int64_t>(MetronomeRhythm::SixteenthTriplet)) {
        error = "Choose a supported metronome rhythm";
        return false;
    }
    const Payload value{{"recordingOnly", p.value("recordingOnly", options.recordingOnly)},
                        {"rhythm", rhythm}, {"eighthNotes", rhythm == static_cast<int>(MetronomeRhythm::Eighth)},
                        {"sound", sound},
                        {"levelDb", levelDb}};
    SQLite::Statement set(
        c.store.db(),
        "INSERT OR REPLACE INTO session_state(key,value) VALUES('transport.metronomeOptions',?)");
    set.bind(1, value.dump());
    set.exec();
    return true;
}
bool metronomeLevelInverse(OpContext &c, const Payload &, Payload &inverse, std::string &) {
    inverse = {{"levelDb", readTransportSettings(c.store).metronomeOptions.levelDb}};
    return true;
}
bool cueVolumeInverse(OpContext &c, const Payload &, Payload &inverse, std::string &) {
    inverse = {{"db", readCueSettings(c.store).volumeDb}};
    return true;
}
bool transportCountIn(OpContext &c, const Payload &p, std::string &error) {
    const auto bars = p.at("bars").get<std::int64_t>();
    if (bars != 0 && bars != 1 && bars != 2 && bars != 4) {
        error = "Count-In must be None, 1, 2 or 4 bars";
        return false;
    }
    SQLite::Statement set(
        c.store.db(),
        "INSERT OR REPLACE INTO session_state(key,value) VALUES('transport.countIn',?)");
    set.bind(1, Payload(bars).dump());
    set.exec();
    return true;
}
bool transportPunch(OpContext &c, const Payload &p, std::string &) {
    SQLite::Statement set(c.db, "INSERT OR REPLACE INTO session_state(key,value) VALUES('transport.punch',?)");
    set.bind(1, p.dump());
    set.exec();
    return true;
}
std::optional<Payload> songStartExtensionRow(SQLite::Database &db) {
    SQLite::Statement query(
        db, "SELECT * FROM extensions WHERE ns=? AND key='songStart' AND scope_kind='project' "
            "AND scope_id IS NULL AND criticality='advisory' AND mime='application/json' AND min_reader=0");
    query.bind(1, arranger_loop::kNamespace);
    return query.executeStep() ? std::optional{detail::captureQueryRow(query)} : std::nullopt;
}
void eraseSongStartExtension(SQLite::Database &db) {
    SQLite::Statement erase(
        db, "DELETE FROM extensions WHERE ns=? AND key='songStart' AND scope_kind='project' AND scope_id IS NULL "
            "AND criticality='advisory' AND mime='application/json' AND min_reader=0");
    erase.bind(1, arranger_loop::kNamespace);
    erase.exec();
}
bool transportSongStart(OpContext &c, const Payload &p, std::string &error) {
    const auto bumpEpoch = [&] {
        std::int64_t nextEpoch = 1;
        SQLite::Statement cur(
            c.store.db(), "SELECT value FROM session_state WHERE key='transport.songStartEpoch'");
        if (cur.executeStep()) {
            const auto parsed = json_reader::parseOrDiscard(cur.getColumn(0).getString());
            if (parsed.is_number_integer() && parsed >= 0 && parsed <= std::numeric_limits<std::int64_t>::max()) {
                const auto previous = detail::signedInteger(parsed);
                if (previous == std::numeric_limits<std::int64_t>::max())
                    throw std::runtime_error("Song start epoch exhausted");
                nextEpoch = previous + 1;
            }
        }
        writeTransportState(c.store.db(), "transport.songStartEpoch", Payload(nextEpoch).dump());
    };
    if (!p.at("on").get<bool>()) {
        c.store.db().exec("DELETE FROM session_state WHERE key='transport.songStart'");
        bumpEpoch();
        return true;
    }
    if (!p.contains("start") || p.at("start").get<std::int64_t>() < 0) {
        error = "Song start needs a nonnegative tick position";
        return false;
    }
    SQLite::Statement set(
        c.store.db(),
        "INSERT OR REPLACE INTO session_state(key,value) VALUES('transport.songStart',?)");
    set.bind(1, p.at("start").dump());
    set.exec();
    bumpEpoch();
    return true;
}
bool transportEditSongStart(OpContext &c, const Payload &p, std::string &error) {
    try {
        if (c.replay && c.replay->asInverse) {
            eraseSongStartExtension(c.db);
            if (const auto ext = p.find("ext_row"); ext != p.end() && !ext->is_null()) {
                if (!ext->is_object() || ext->value("ns", std::string{}) != arranger_loop::kNamespace ||
                    ext->value("key", std::string{}) != "songStart" ||
                    ext->value("scope_kind", std::string{}) != "project" ||
                    !ext->contains("scope_id") || !ext->at("scope_id").is_null())
                    throw std::runtime_error("captured song start extension row is invalid");
                detail::restoreRow(c.db, "extensions", *ext);
            }
            return true;
        }
        const bool on = p.at("on").get<bool>();
        const auto epoch = p.contains("epoch") ? detail::signedInteger(p.at("epoch")) : std::int64_t{0};
        if (epoch < 0) {
            error = "Song start epoch must be nonnegative";
            return false;
        }
        const auto existing = songStartExtensionRow(c.db);
        Payload data = Payload::object();
        if (existing) {
            const auto& bytes = existing->at("data").get_binary();
            if (bytes.empty()) throw std::runtime_error("Empty Song Start extension");
            data = json_reader::parseOrDiscard({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
            if (!data.is_object()) throw std::runtime_error("Invalid Song Start extension");
        }
        data["on"] = on;
        data["epoch"] = epoch;
        if (!on) data.erase("start");
        if (on) {
            if (!p.contains("start")) {
                error = "Song start needs a nonnegative tick position";
                return false;
            }
            const auto start = detail::signedInteger(p.at("start"));
            if (start < 0) {
                error = "Song start needs a nonnegative tick position";
                return false;
            }
            data["start"] = start;
        }
        const auto text = data.dump();
        if (existing) {
            SQLite::Statement update(c.db, "UPDATE extensions SET data=? WHERE id=?");
            update.bind(1, static_cast<const void *>(text.data()), static_cast<int>(text.size()));
            update.bind(2, detail::signedInteger(existing->at("id")));
            update.exec();
        } else {
            SQLite::Statement insert(
                c.db, "INSERT INTO extensions(ns,key,scope_kind,scope_id,criticality,min_reader,mime,data) "
                      "VALUES(?,'songStart','project',NULL,'advisory',0,'application/json',?)");
            insert.bind(1, arranger_loop::kNamespace);
            insert.bind(2, static_cast<const void *>(text.data()), static_cast<int>(text.size()));
            insert.exec();
        }
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}
bool songStartInverse(OpContext &c, const Payload &, Payload &inverse, std::string &error) {
    try {
        const auto row = songStartExtensionRow(c.db);
        inverse = {{"ext_row", row ? *row : Payload{}}};
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}
bool transportLaunchQuantization(OpContext& c, const Payload& p, std::string& error) {
    const auto& code = p.at("code");
    if (!code.is_number_integer() || code < 0 ||
        code > static_cast<std::int32_t>(LaunchQuantization::ThirtySecond)) {
        error = "launch quantization needs a code between 0 and 13";
        return false;
    }
    SQLite::Statement set(c.db,
        "INSERT OR REPLACE INTO session_state(key,value) VALUES('transport.launchQuantization',?)");
    set.bind(1, code.dump());
    set.exec();
    return true;
}
bool sessionFollowActions(OpContext& c, const Payload& p, std::string&) {
    SQLite::Statement set(c.db, "INSERT OR REPLACE INTO session_state(key,value) "
                                "VALUES('session.followActionsEnabled',?)");
    set.bind(1, p.at("on").dump());
    set.exec();
    return true;
}
bool transportLoop(OpContext& c,const Payload& p,std::string& error){return transportSetting(c,p,error,true);}
bool transportMetronome(OpContext& c,const Payload& p,std::string& error){return transportSetting(c,p,error,false);}

// --- field tables ---------------------------------------------------------------

constexpr Field kFScaleMode[] = {{"enabled", FieldType::Bool, true}, {"root", FieldType::Int, true},
                                 {"scale", FieldType::Text, true}};
constexpr Field kFTimeRuler[] = {{"format", FieldType::Int, true}};
constexpr Field kFProjectName[] = {{"name", FieldType::Text, true}};
constexpr Field kFSummingEnabled[] = {{"id", FieldType::Int, true}, {"enabled", FieldType::Bool, true}};
constexpr Field kFSummingFlavor[] = {{"id", FieldType::Int, true}, {"flavor", FieldType::Text, true}};
constexpr Field kFSummingDrive[] = {{"id", FieldType::Int, true}, {"db", FieldType::Real, true}};
constexpr Field kFTrackRole[] = {{"id", FieldType::Int, true}, {"role", FieldType::Text, false}};
// CTL-02: the `tracks.kind` CHECK list, so a caller is refused naming the key
// rather than by the database.
constexpr std::string_view kTrackKinds[] = {
    "audio", "midi", "instrument", "group", "return", "master", "vca",
    "marker", "tempo", "signature", "chord", "arranger", "video", "transposition"};
constexpr Field kFTrackCreate[] = {
    {"id", FieldType::Int, true, "the new track's id; ops never allocate ids (nextIds)"},
    {"kind", FieldType::Text, true, "what the track is; group, return and master bind a role",
     kTrackKinds},
    {"name", FieldType::Text, false, "its name"},
    {"parent", FieldType::Int, false, "the group track it sits in; absent or null: top level"},
    {"index", FieldType::Int, false, "its position among its siblings, from 0"},
    {"contents", FieldType::Object, false, "captured contents, as undo restores them"}};
constexpr Field kFId[] = {{"id", FieldType::Int, true}};
constexpr Field kFClipCreate[] = {{"id", FieldType::Int, true},
                                  {"track", FieldType::Int, true},
                                  {"kind", FieldType::Text, true},
                                  {"name", FieldType::Text, false},
                                  {"pos", FieldType::Int, true},
                                  {"length", FieldType::Int, true},
                                  {"audio", FieldType::Object, false}};
constexpr Field kFAudioAttach[] = {{"id",FieldType::Int,true},{"media",FieldType::Int,true},{"frames",FieldType::Int,true}};
constexpr Field kFClipMove[] = {{"id", FieldType::Int, true},
                                {"to", FieldType::Int, true},
                                {"track", FieldType::Int, true},
                                {"_keepOverlap", FieldType::Bool, false}};
constexpr Field kFClipResize[] = {{"id", FieldType::Int, true},
                                  {"pos", FieldType::Int, true},
                                  {"length", FieldType::Int, true}};
// A note's persisted id is a full uint64 (ANOT; note_diff and note_flags read
// it with noteIdValue): the one Int the boundary lets above INT64_MAX.
constexpr Field kFNoteId{.key = "note", .type = FieldType::Int, .required = true, .fullUint64 = true};
constexpr Field kFNoteFull[] = {{"clip", FieldType::Int, true},
                                kFNoteId,
                                {"start", FieldType::Int, true},
                                {"dur", FieldType::Int, true},
                                {"key", FieldType::Int, true},
                                {"vel", FieldType::Int, false},
                                {"velOff", FieldType::Int, false},
                                {"chan", FieldType::Int, false},
                                {"prob", FieldType::Int, false},
                                {"cents", FieldType::Real, false}};
constexpr Field kFNoteRef[] = {{"clip", FieldType::Int, true},
                               kFNoteId};
constexpr Field kFNoteMove[] = {{"clip", FieldType::Int, true},
                                kFNoteId,
                                {"start", FieldType::Int, true},
                                {"key", FieldType::Int, true}};
constexpr Field kFNoteResize[] = {{"clip", FieldType::Int, true},
                                  kFNoteId,
                                  {"dur", FieldType::Int, true}};
constexpr Field kFNoteVel[] = {{"clip", FieldType::Int, true},
                               kFNoteId,
                               {"vel", FieldType::Int, true}};
constexpr Field kFNoteMute[] = {{"clip",FieldType::Int,true},kFNoteId,
                                {"muted",FieldType::Bool,true}};
constexpr Field kFTempoIns[] = {{"pos", FieldType::Int, true},
                                {"bpm", FieldType::Real, true},
                                {"curve", FieldType::Int, false},
                                {"id", FieldType::Int, false},
                                {"tension", FieldType::Real, false}};
constexpr Field kFPos[] = {{"pos", FieldType::Int, true}};
constexpr Field kFSigIns[] = {{"pos", FieldType::Int, true},
                              {"num", FieldType::Int, true},
                              {"den", FieldType::Int, true}};
// CTL-02: the `routing` table's CHECK lists.
constexpr std::string_view kRoutingEnds[] = {"track", "device", "hw_in", "hw_out"};
constexpr std::string_view kRoutingKinds[] = {"main", "send", "sidechain", "vca", "cue"};
constexpr Field kFMidiTrackOutput[] = {
    {"id", FieldType::Int, true, "Source MIDI track"},
    {"destination", FieldType::Int, false, "Receiving MIDI track, absent to clear MIDI To"},
    {"channel", FieldType::Int, false, "Destination MIDI channel, 1 through 16"},
};
constexpr Field kFRouting[] = {
    {"id", FieldType::Int, true, "the new routing row's id; ops never allocate ids (nextIds)"},
    {"srcKind", FieldType::Text, true, "what the signal leaves", kRoutingEnds},
    {"src", FieldType::Int, true, "the source's id"},
    {"dstKind", FieldType::Text, true, "what the signal enters", kRoutingEnds},
    {"dst", FieldType::Int, true, "the destination's id"},
    {"kind", FieldType::Text, true,
     "main: the output; send: to a return; sidechain: a key; vca; cue", kRoutingKinds},
    {"row", FieldType::Object, false, "a captured row, as undo restores it"},
    {"sendTapRow", FieldType::Object, false, "a captured individual send tap restored by undo"},
    {"keyTap", FieldType::Text, false, "device key source tap: pre_fx, post_fx or post_mixer"},
    {"midiPort", FieldType::Text, false, "MIDI output identifier from Settings"},
    {"midiChannel", FieldType::Int, false, "MIDI hardware output channel, 1 through 16"},
    {"mpeZone", FieldType::Text, false, "Optional lower or upper MPE output zone, from format 1.28"},
    {"mpeMembers", FieldType::Int, false, "MPE zone member count, 1 through 15, paired with mpeZone"}};
constexpr Field kFChainCreate[] = {{"id", FieldType::Int, true},
                                   {"track", FieldType::Int, false},
                                   {"device", FieldType::Int, false},
                                   {"ord", FieldType::Int, false},
                                   {"name", FieldType::Text, false},
                                   {"_note", FieldType::Text, false},
                                   {"_noteId", FieldType::Int, false},
                                   {"color", FieldType::Int, false},
                                   {"muted", FieldType::Bool, false},
                                   {"soloed", FieldType::Bool, false},
                                   {"keyZone", FieldType::Array, false},
                                   {"velZone", FieldType::Array, false},
                                   {"chainZone", FieldType::Array, false},
                                   {"drum", FieldType::Object, false, "Drum Rack note mapping or return"},
                                   {"mix", FieldType::Object, false, "legacy chain mix for Undo"},
                                   {"contents", FieldType::Object, false, "captured chain subtree for Undo"}};
constexpr Field kFDrumMapping[] = {{"id", FieldType::Int, true}, {"receive", FieldType::Int, false},
                                    {"play", FieldType::Int, false}, {"choke", FieldType::Int, false}};
constexpr Field kFDrumSend[] = {{"id", FieldType::Int, true}, {"chain", FieldType::Int, false},
                                 {"returnChain", FieldType::Int, false}, {"returnTrack", FieldType::Int, false},
                                 {"db", FieldType::Real, false}};
constexpr Field kFChainVolume[] = {{"id", FieldType::Int, true}, {"db", FieldType::Real, true}};
constexpr Field kFChainPan[] = {{"id", FieldType::Int, true}, {"pan", FieldType::Real, true}};
constexpr Field kFChainMixRestore[] = {{"id", FieldType::Int, true}, {"row", FieldType::Object, false}};
constexpr Field kFDeviceInsert[] = {{"id", FieldType::Int, true},
                                    {"chain", FieldType::Int, true},
                                    {"ord", FieldType::Int, false},
                                    {"ref", FieldType::Int, false},
                                    {"name", FieldType::Text, false},
                                    {"enabled", FieldType::Bool, false},
                                    {"rack", FieldType::Bool, false},
                                    {"preset", FieldType::Text, false},
                                    {"latency", FieldType::Int, false},
                                    {"always", FieldType::Bool, false},
                                    {"missing", FieldType::Bool, false},
                                    {"params", FieldType::Array, false},
                                    {"state", FieldType::Array, false},
                                    {"route", FieldType::Text, false},
                                    {"mpeZone", FieldType::Text, false},
                                    {"mpeMembers", FieldType::Int, false},
                                    {"panel", FieldType::Array, false},
                                    {"axes", FieldType::Array, false},
                                    {"rackKind", FieldType::Text, false},
                                    {"remoteHost", FieldType::Int, false},
                                    {"contents", FieldType::Object, false, "causal device and owned dependants, captured for Undo"}};
constexpr Field kFDeviceMove[] = {{"id", FieldType::Int, true},
                                  {"chain", FieldType::Int, true},
                                  {"ord", FieldType::Int, true}};
// `norm` is OPTIONAL-and-nullable, following the convention `track.setParent`
// set for `parent`: the validator treats an explicit null on an optional field
// as "clear this". A null `norm` MEANS the parameter has no stored row -- see
// the absence problem in the handler comment; it is what keeps this
// coalescable op's inverse symmetric.
//
// The handler then insists the KEY is present, which the validator cannot
// express. Omitting `norm` entirely and deleting the row would be a silent
// discard of a parameter value from a typo, and the closed-schema check only
// catches a misspelling, not an absence.
constexpr Field kFDeviceParam[] = {{"dev", FieldType::Int, true},
                                   {"param", FieldType::Text, true},
                                   {"norm", FieldType::Real, false},
                                   {"real", FieldType::Real, false},
                                   {"display", FieldType::Text, false}};
constexpr Field kFDeviceState[] = {{"dev", FieldType::Int, true},
                                   {"role", FieldType::Text, true},
                                   {"hash", FieldType::Text, false},
                                   {"hint", FieldType::Text, false},
                                   {"undoLiveHash", FieldType::Text, false,
                                    "BLAKE3 of the actual opening state to deliver to the live plugin on Undo",
                                    {}, std::nullopt, std::nullopt, 64}};
// ADR-0146, ADR-0149: `route` optional-and-nullable, `device.setParam`'s
// `norm` convention: null (or absent in an inverse) clears the row, which is
// Auto. The handler still insists the key is present.
// ADR-0154: `params` optional-and-nullable, the same convention: null (or
// absent in an inverse) is Live's default panel; an array, even empty, is a
// configured one. The handler insists the key is present.
constexpr Field kFDevicePanel[] = {{"dev", FieldType::Int, true},
                                   {"params", FieldType::Array, false},
                                   {"axes", FieldType::Array, false},
                                   {"macroMappings", FieldType::Array, false}};
constexpr Field kFDeviceMpe[] = {{"dev", FieldType::Int, true},
                                {"mpeZone", FieldType::Text, false},
                                {"mpeMembers", FieldType::Int, false}};
constexpr Field kFDeviceRoute[] = {{"dev", FieldType::Int, true},
                                   {"route", FieldType::Text, false}};
constexpr Field kFDevicePreset[] = {{"dev", FieldType::Int, true},
                                    {"preset", FieldType::Text, true}};
constexpr Field kFPeerParent[] = {{"id", FieldType::Int, true}, {"parent", FieldType::Int, false}};
constexpr Field kFSetParent[] = {{"id", FieldType::Int, true},
                                 {"parent", FieldType::Int, false},
                                 {"companions", FieldType::Array, false, "other parent moves in this edit",
                                  {}, {}, {}, {}, {}, kFPeerParent},
                                 {"groupedSends", FieldType::Array, false,
                                  "captured grouped sends restored by Undo"}};
constexpr Field kFInfoText[] = {{"kind", FieldType::Text, true}, {"id", FieldType::Int, true},
                                 {"text", FieldType::Text, true}, {"_row", FieldType::Int, false}};
constexpr Field kFRemarkAdd[] = {{"id", FieldType::Int, true},
                                 {"kind", FieldType::Text, true},
                                 {"target", FieldType::Int, true},
                                 {"param", FieldType::Text, false},
                                 {"author", FieldType::Text, true},
                                 {"detail", FieldType::Text, false},
                                 {"text", FieldType::Text, true},
                                 {"created", FieldType::Int, true},
                                 {"resolved", FieldType::Bool, false}};
constexpr Field kFRemarkEdit[] = {{"id", FieldType::Int, true},
                                  {"text", FieldType::Text, true}};
constexpr Field kFRemarkResolve[] = {{"id", FieldType::Int, true},
                                     {"resolved", FieldType::Bool, true}};
constexpr Field kFTransportSeek[] = {{"pos", FieldType::Int, true}};
constexpr Field kFTransportFlag[] = {{"on", FieldType::Bool, true}};
constexpr Field kFMetronomeOptions[] = {{"recordingOnly", FieldType::Bool, false},
                                        {"eighthNotes", FieldType::Bool, false},
                                        {"rhythm", FieldType::Int, false},
                                        {"sound", FieldType::Int, false},
                                        {"levelDb", FieldType::Real, false}};
constexpr Field kFMetronomeLevel[] = {{"levelDb", FieldType::Real, true}};
constexpr Field kFTransportCountIn[] = {{"bars", FieldType::Int, true}};
constexpr Field kFTransportQuantization[] = {{"code", FieldType::Int, true}};
constexpr Field kFTransportPunch[] = {{"in", FieldType::Bool, true}, {"out", FieldType::Bool, true}};
constexpr Field kFTransportSongStart[] = {{"on", FieldType::Bool, true},
                                          {"start", FieldType::Int, false}};
constexpr Field kFTransportEditSongStart[] = {{"on", FieldType::Bool, true},
                                              {"start", FieldType::Int, false},
                                              {"epoch", FieldType::Int, false}};
constexpr Field kFTransportLoop[] = {{"on", FieldType::Bool, true},
                                     {"start", FieldType::Int, false},
                                     {"end", FieldType::Int, false}};
constexpr Field kFTransportLoopRange[] = {{"start", FieldType::Int, true}, {"end", FieldType::Int, true}};

constexpr Field kFMarkerCreate[]={{"id",FieldType::Int,true},{"pos",FieldType::Int,true},{"time_base",FieldType::Int,false},
    {"name",FieldType::Text,false},{"kind",FieldType::Text,false},{"length",FieldType::Int,false},{"color",FieldType::Int,false},
    {"note",FieldType::Text,false},{"prompt",FieldType::Text,false}};
constexpr Field kFClipMarker[] = {{"id",FieldType::Int,true},{"ticks",FieldType::Int,true}};
constexpr Field kFClipLoop[] = {{"id",FieldType::Int,true},{"on",FieldType::Bool,true},
    {"start",FieldType::Int,false},{"length",FieldType::Int,false}};
constexpr Field kFClipSignature[] = {{"id",FieldType::Int,true},{"num",FieldType::Int,false},{"den",FieldType::Int,false}};
constexpr Field kFRememberClipScale[] = {{"root", FieldType::Int}, {"scale", FieldType::Text}, {"mask", FieldType::Int}};
constexpr Field kFClipProgram[] = {
    {"id", FieldType::Int}, {"bank", FieldType::Int, false, "Bank (MSB)", {}, 1.0, 128.0},
    {"subBank", FieldType::Int, false, "Sub-Bank (LSB)", {}, 1.0, 128.0},
    {"program", FieldType::Int, false, "Program", {}, 1.0, 128.0}};
constexpr Field kFClipScale[] = {{"id",FieldType::Int,true},{"root",FieldType::Int,false},
    {"scale",FieldType::Text,false},{"mask",FieldType::Int,false},
    {.key="remember", .type=FieldType::Object, .required=false, .description="Scale remembered while inheriting", .items=kFRememberClipScale}};
constexpr Field kFMarkerId[]={{"id",FieldType::Int,true}};
constexpr Field kFMarkerMove[]={{"id",FieldType::Int,true},{"pos",FieldType::Int,true}};
constexpr Field kFMarkerName[]={{"id",FieldType::Int,true},{"name",FieldType::Text,true}};
constexpr Field kFPaletteColor[]={{"id",FieldType::Int,true},{"color",FieldType::Int,false}};
constexpr Field kFMarkerText[]={{"id",FieldType::Int,true},{"text",FieldType::Text,true}};
constexpr Field kFMarkerLength[]={{"id",FieldType::Int,true},{"length",FieldType::Int,true}};

constexpr Field kFCueFirst[]={{"first",FieldType::Int,false,"legacy stereo pair"},
                              {"output_ref",FieldType::Text,false,"ext:stereo:L or ext:mono:N"}};
constexpr Field kFCueDb[]={{"db",FieldType::Real,true}};
constexpr Field kFCueTrack[]={{"id",FieldType::Int,true},{"on",FieldType::Bool,true}};
constexpr Field kFCueReference[]={{"on",FieldType::Bool,true},{"id",FieldType::Int,false}};

// --- track.setParent: the first op that is not a function of one row -------
//
// ADR-0044 requires that parenting a track into a group route it to that
// group's bus IN THE SAME TRANSACTION, so there is no state in which a track is
// visually inside a group and still routed to the master. That makes this the
// first op in the catalogue that touches two tables, and it was a generated
// scalar until ADR-0065.
//
// The routing model it implements (ADR-0065, SPEC 6.1):
//
//   * NO main row      -> the default: route to my parent, or to the master if
//                         I have none. The common case stores nothing.
//   * an 'auto' row    -> a materialisation of that default; grouping keeps it
//                         pointing at the right place.
//   * a 'user' row     -> the user's own routing. Grouping NEVER touches it.
//
// Absence-means-default is what keeps this op from having to INVENT a routing
// row id. ADR-0021 7.3 says an id comes from the payload and never from SQLite,
// because undo-then-redo must return the same id or every later op referencing
// it points at nothing -- so an op that inserts a row needs that row's id in
// its payload. Making the default implicit means nothing is inserted, so
// nothing needs an id, and the payload stays `{id, parent}`.

namespace {

/// Where a track's audio goes by default: its parent, or the master.
/// `std::nullopt` means nowhere -- a project with no master and no parent,
/// which is legal and silent rather than an error.
std::optional<std::int64_t> defaultDestination(OpContext& c,
                                               std::optional<std::int64_t> parent) {
    if (parent) return parent;
    SQLite::Statement st(c.db,
        "SELECT id FROM tracks WHERE kind = 'master' ORDER BY id LIMIT 1");
    if (st.executeStep()) return st.getColumn(0).getInt64();
    return std::nullopt;
}

/// The track's own main output row, if it has one. Returns (rowId, dst, origin).
struct MainRoute {
    std::int64_t rowId = 0;
    std::int64_t dst = 0;
    std::string origin;
    bool found = false;
};

MainRoute findMainRoute(OpContext& c, std::int64_t trackId) {
    MainRoute r;
    SQLite::Statement st(c.db,
        "SELECT id, dst_id, origin FROM routing "
        "WHERE src_kind = 'track' AND src_id = ? AND kind = 'main' "
        "ORDER BY id LIMIT 1");
    st.bind(1, trackId);
    if (st.executeStep()) {
        r.rowId = st.getColumn(0).getInt64();
        r.dst = st.getColumn(1).getInt64();
        r.origin = st.getColumn(2).getString();
        r.found = true;
    }
    return r;
}

std::vector<std::int64_t> disconnectedGroupSends(OpContext& c, std::int64_t moving,
                                                 std::optional<std::int64_t> parent) {
    SQLite::Statement sends(c.db,
        "SELECT r.id,r.src_id,r.dst_id FROM routing r JOIN tracks dst ON dst.id=r.dst_id "
        "WHERE r.kind='send' AND r.src_kind='track' AND r.dst_kind='track' "
        "AND dst.kind='return' AND (dst.parent_id IS NOT NULL OR dst.id=?) ORDER BY r.id");
    sends.bind(1, moving);
    std::vector<std::int64_t> result;
    while (sends.executeStep()) {
        const auto src = sends.getColumn(1).getInt64();
        const auto dst = sends.getColumn(2).getInt64();
        if (allowedSendToGroupedReturn(c.db, src, dst) &&
            !allowedSendToGroupedReturn(c.db, src, dst, moving, parent))
            result.push_back(sends.getColumn(0).getInt64());
    }
    return result;
}

using ParentMoves = std::map<std::int64_t, std::optional<std::int64_t>>;

std::optional<std::int64_t> requestedParent(const Payload& move) {
    const auto parent = move.find("parent");
    if (parent == move.end() || parent->is_null()) return std::nullopt;
    return detail::signedInteger(*parent);
}

ParentMoves parentMoves(const Payload& p) {
    ParentMoves result{{detail::signedInteger(p.at("id")), requestedParent(p)}};
    if (const auto peers = p.find("companions"); peers != p.end()) {
        if (!peers->is_array()) throw std::runtime_error("parent companions must be an array");
        for (const auto& peer : *peers) {
            const auto id = detail::signedInteger(peer.at("id"));
            if (!result.emplace(id, requestedParent(peer)).second)
                throw std::runtime_error("a track has more than one requested parent");
        }
    }
    return result;
}

std::vector<std::int64_t> disconnectedGroupSends(OpContext& c, const ParentMoves& moves) {
    if (moves.size() == 1)
        return disconnectedGroupSends(c, moves.begin()->first, moves.begin()->second);

    struct Track {
        std::optional<std::int64_t> parent;
        bool group = false;
    };
    std::map<std::int64_t, Track> tracks;
    SQLite::Statement forest(c.db, "SELECT id, parent_id, kind='group' FROM tracks");
    while (forest.executeStep()) {
        const auto id = forest.getColumn(0).getInt64();
        const auto parent = forest.getColumn(1);
        tracks.emplace(id, Track{parent.isNull() ? std::nullopt : std::optional{parent.getInt64()},
                                 forest.getColumn(2).getInt() != 0});
    }
    for (const auto& [id, parent] : moves) {
        const auto original = tracks.find(id);
        if (original == tracks.end()) throw std::runtime_error("no such track");
        original->second.parent = parent;
    }

    SQLite::Statement sends(c.db,
        "SELECT r.id,r.src_id,r.dst_id FROM routing r JOIN tracks dst ON dst.id=r.dst_id "
        "WHERE r.kind='send' AND r.src_kind='track' AND r.dst_kind='track' AND dst.kind='return' ORDER BY r.id");
    std::vector<std::int64_t> lost;
    while (sends.executeStep()) {
        const auto source = sends.getColumn(1).getInt64();
        const auto destination = sends.getColumn(2).getInt64();
        const auto owner = tracks.at(destination).parent;
        if (!owner) continue;
        const auto group = tracks.find(*owner);
        if (group == tracks.end() || !group->second.group) continue;
        // Check the final forest. Keep the walk finite on an already damaged
        // file even when this edit touches another part of its tree.
        bool allowed = false;
        std::set<std::int64_t> seen;
        for (auto track = tracks.find(source); track != tracks.end() && track->second.parent;
             track = tracks.find(*track->second.parent)) {
            if (*track->second.parent == *owner) {
                allowed = true;
                break;
            }
            if (!seen.insert(track->first).second) break;
        }
        if (!allowed && allowedSendToGroupedReturn(c.db, source, destination))
            lost.push_back(sends.getColumn(0).getInt64());
    }
    return lost;
}

void setTrackParent(OpContext& c, std::int64_t id, const std::optional<std::int64_t>& parent) {
    SQLite::Statement write(c.db, "UPDATE tracks SET parent_id=? WHERE id=?");
    if (parent) write.bind(1, *parent);
    else write.bind(1);
    write.bind(2, id);
    if (write.exec() == 0) throw std::runtime_error("no such track");

    // Only a materialised default follows the single source's parent.
    const auto route = findMainRoute(c, id);
    if (!route.found || route.origin != "auto") return;
    const auto dst = defaultDestination(c, parent);
    if (dst) {
        SQLite::Statement update(c.db, "UPDATE routing SET dst_id=? WHERE id=?");
        update.bind(1, *dst);
        update.bind(2, route.rowId);
        update.exec();
    } else {
        SQLite::Statement remove(c.db, "DELETE FROM routing WHERE id=?");
        remove.bind(1, route.rowId);
        remove.exec();
    }
}

}  // namespace

bool trackSetParentApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto moves = parentMoves(p);
        // Validate against all intended parents before writing a partial tree.
        for (const auto& [id, parent] : moves) {
            if (!parent) continue;
            auto at = parent;
            for (int steps = 0; at; ++steps) {
                if (*at == id) { err = "that would put the track inside itself"; return false; }
                if (steps > 10000) { err = "the track forest already has a cycle"; return false; }
                const auto moved = moves.find(*at);
                if (moved != moves.end()) {
                    at = moved->second;
                } else {
                    SQLite::Statement up(c.db, "SELECT parent_id FROM tracks WHERE id=?");
                    up.bind(1, *at);
                    if (!up.executeStep() || up.getColumn(0).isNull()) break;
                    at = up.getColumn(0).getInt64();
                }
            }
        }

        const auto lostSends = disconnectedGroupSends(c, moves);
        const auto recorded = recordedRoutingInverse(c, "track.setParent");
        const bool recordedScope = recorded && recorded->contains("routingCaptureVersion");
        if (recordedScope) {
            if (recorded->at("routingCaptureVersion") != 1)
                throw std::runtime_error("unsupported routing capture version");
            if (c.replay->asInverse) {
                if (!lostSends.empty())
                    throw std::runtime_error("parent inverse would disconnect additional sends");
            } else {
                const auto images = detail::captureRouting(c.db, lostSends);
                const auto stored = recorded->value("groupedSends", Payload::array());
                if (!stored.is_array() || stored.size() != images.size())
                    throw std::runtime_error("recorded parent edit no longer matches its send set");
                for (std::size_t index = 0; index < images.size(); ++index) {
                    if (images[index] != stored.at(index).at("routingContents"))
                        throw std::runtime_error("recorded parent edit no longer matches its routing contents");
                }
            }
        }
        for (const auto& [id, parent] : moves) setTrackParent(c, id, parent);
        if (!lostSends.empty()) {
            if (!c.replay || recordedScope) {
                detail::deleteRouting(c.db, lostSends);
            } else {
                SQLite::Statement removeSend(c.db, "DELETE FROM routing WHERE id=?");
                for (const auto routeId : lostSends) {
                    removeSend.reset();
                    removeSend.bind(1, routeId);
                    removeSend.exec();
                }
            }
        }
        if (const auto captured = p.find("groupedSends"); captured != p.end()) {
            for (const auto& send : *captured) {
                const auto& row = send.at("route");
                if (row.at("kind") != "send" || row.at("src_kind") != "track" ||
                    row.at("dst_kind") != "track" ||
                    !allowedSendToGroupedReturn(c.db, detail::signedInteger(row.at("src_id")),
                                                detail::signedInteger(row.at("dst_id"))))
                    throw std::runtime_error("captured send is outside its return's group");
                if (send.contains("routingContents")) {
                    if (!c.replay || !c.replay->asInverse || c.replay->opType != "track.setParent" ||
                        send.contains("tap"))
                        throw std::runtime_error("routing contents require a parent edit inverse");
                    detail::restoreRouting(c.db, row, send.at("routingContents"));
                } else {
                    detail::restoreRow(c.db, "routing", row);
                    if (send.contains("tap")) {
                        if (detail::signedInteger(send.at("tap").at("routing_id")) != detail::signedInteger(row.at("id")))
                            throw std::runtime_error("captured send tap belongs to another route");
                        detail::restoreRow(c.db, "routing_send_taps", send.at("tap"));
                    }
                }
            }
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool trackSetParentInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto id = detail::signedInteger(p.at("id"));
        const auto moves = parentMoves(p);
        inv = Payload{{"id", id}};
        SQLite::Statement before(c.db, "SELECT parent_id FROM tracks WHERE id=?");
        for (const auto& [track, parent] : moves) {
            (void)parent;
            before.bind(1, track);
            if (!before.executeStep()) { err = "no such track to capture"; return false; }
            const auto current = before.getColumn(0);
            const auto saved = current.isNull() ? Payload(nullptr) : Payload(current.getInt64());
            if (track == id) {
                inv["parent"] = saved;
            } else {
                if (!inv.contains("companions")) inv["companions"] = Payload::array();
                inv["companions"].push_back({{"id", track}, {"parent", saved}});
            }
            before.reset();
        }

        const auto losing = disconnectedGroupSends(c, moves);
        inv["routingCaptureVersion"] = 1;
        if (!losing.empty()) {
            auto images = detail::captureRouting(c.db, losing);
            inv["groupedSends"] = Payload::array();
            for (std::size_t i = 0; i < losing.size(); ++i) {
                const auto route = detail::captureRow(c.db, "routing", "id", losing[i]);
                inv["groupedSends"].push_back({{"route", *route}, {"routingContents", std::move(images[i])}});
            }
        }

        // The routing row is NOT captured, and that is the point of ADR-0065.
        // Re-applying setParent with the old parent recomputes the same
        // destination from the same rule, so the inverse is symmetric and the
        // row id is never invented. A captured dst would also be wrong the
        // moment the old parent was itself moved in between.
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}


// --- devices: the nine ops of OPS.md 9.7 -----------------------------------
//
// Three of them are generated scalars in kScalars above. These six are not,
// and each is hand-written for a reason worth naming:
//
//   device.insert/remove  a device carries its parameter values and its opaque
//                         state, so the pair has to move all three together or
//                         undoing a delete returns a device at its defaults.
//   device.move           two columns, and reordering a chain is what it means.
//   device.setParam       the UPSERT, and the absence problem below.
//   device.loadState      content-addressed bytes (ADR-0038).
//   device.setPreset      a capture, because the name and the state change
//                         together and only the name lives in `devices`.
//
// THE ABSENCE PROBLEM, which is the one that would have been got wrong.
// `plugin_params` holds a row only for a parameter somebody has touched. So
// the inverse of "set cutoff to 0.8" is NOT always "set cutoff to 0.5" -- when
// no row existed before, the inverse is "there was no row", and re-applying it
// as a value leaves a row that was not there. ADR-0021's oracle compares
// BYTES, so that surfaces as a replay mismatch rather than as anything a user
// would notice, weeks later, in an unrelated branch.
//
// Hence `norm: null` means absence, and the op deletes the row. That keeps the
// inverse SYMMETRIC -- the same op with swapped arguments -- which OPS.md 9.7
// requires because setParam is coalescable and validate_ops.py check 6 refuses
// a coalescable op with a state-capture inverse.
//
// None of these allocates an id for a plugin_params or plugin_state row,
// because ADR-0057 removed those surrogate keys. Both tables are keyed on
// their natural key, so every write here is an UPSERT and ADR-0021 7.3 has
// nothing to say about it.

namespace {

/// Read `plugin_params` for one device into an array the insert path can
/// replay. Used only by inverse builders, which run before apply inside the
/// caller's transaction (OPS.md 6.1).
Payload captureParams(OpContext& c, std::int64_t deviceId) {
    Payload arr = Payload::array();
    SQLite::Statement st(c.db,
        "SELECT param_id, name, normalized_value, real_value, display, unit, flags "
        "FROM plugin_params WHERE device_id = ? ORDER BY param_id");
    st.bind(1, deviceId);
    while (st.executeStep()) {
        Payload row = Payload::object();
        row["param"]   = st.getColumn(0).getString();
        row["name"]    = st.getColumn(1).getString();
        row["norm"]    = st.getColumn(2).getDouble();
        if (st.getColumn(3).isNull()) row["real"] = nullptr;
        else                          row["real"] = st.getColumn(3).getDouble();
        row["display"] = st.getColumn(4).getString();
        row["unit"]    = st.getColumn(5).getString();
        row["flags"]   = st.getColumn(6).getInt64();
        arr.push_back(std::move(row));
    }
    return arr;
}

/// Same for `plugin_state`. Only hashes travel -- the bytes stay in
/// `state_blobs`, which is the whole of ADR-0038: twenty tweaks that end where
/// they started cost one blob, and an undo log that inlined them would be the
/// largest thing in the file.
Payload captureState(OpContext& c, std::int64_t deviceId) {
    Payload arr = Payload::array();
    SQLite::Statement st(c.db,
        "SELECT stream_role, state_hash, format_hint FROM plugin_state "
        "WHERE device_id = ? ORDER BY stream_role");
    st.bind(1, deviceId);
    while (st.executeStep()) {
        Payload row = Payload::object();
        row["role"] = st.getColumn(0).getString();
        row["hash"] = st.getColumn(1).getString();
        row["hint"] = st.getColumn(2).getString();
        arr.push_back(std::move(row));
    }
    return arr;
}

std::int64_t deviceInteger(const Payload& value,const char* key,std::int64_t fallback=0) {
    if(!value.contains(key))return fallback;
    const auto& number=value.at(key);
    if(!number.is_number_integer() ||
       (number.is_number_unsigned() && number.get<std::uint64_t>()>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())))
        throw std::runtime_error(std::string("device integer outside signed 64-bit range: ")+key);
    return number.get<std::int64_t>();
}
void replayParams(OpContext& c, std::int64_t deviceId, const Payload& arr) {
    if (!arr.is_array()) return;
    for (const auto& row : arr) {
        SQLite::Statement st(c.db,
            "INSERT INTO plugin_params(device_id, param_id, name, normalized_value, "
            "real_value, display, unit, flags) VALUES (?,?,?,?,?,?,?,?)");
        st.bind(1, deviceId);
        st.bind(2, row.at("param").get<std::string>());
        st.bind(3, row.value("name", std::string{}));
        st.bind(4, row.value("norm", 0.0));
        if (row.contains("real") && !row.at("real").is_null())
            st.bind(5, row.at("real").get<double>());
        else
            st.bind(5);
        st.bind(6, row.value("display", std::string{}));
        st.bind(7, row.value("unit", std::string{}));
        st.bind(8, deviceInteger(row,"flags"));
        st.exec();
    }
}

void replayState(OpContext& c, std::int64_t deviceId, const Payload& arr) {
    if (!arr.is_array()) return;
    for (const auto& row : arr) {
        SQLite::Statement st(c.db,
            "INSERT INTO plugin_state(device_id, stream_role, state_hash, format_hint) "
            "VALUES (?,?,?,?)");
        st.bind(1, deviceId);
        st.bind(2, row.at("role").get<std::string>());
        st.bind(3, row.at("hash").get<std::string>());
        st.bind(4, row.value("hint", std::string{}));
        st.exec();
    }
}

}  // namespace

// --- chain.create / chain.delete -------------------------------------------
//
// Not among the nine device ops, and added anyway: a device's `chain_id` is
// NOT NULL and references `device_chains`, so with foreign keys on there is no
// way to reach `device.insert` through the op log without one of these. Nine
// ops that cannot be exercised by the round-trip corpus are nine ops whose
// freedom from ambient state is unproven, which is the only property that test
// can establish.
//
// The exactly-one-owner CHECK is the schema's (a chain hangs off a rack device
// or directly off a track, never both and never neither), so this does not
// restate it -- a payload with both set fails at the INSERT, loudly.

// SC-308. No row is different from swatch zero. A track's own device
// chain has no independent palette, only a rack's child chains do.
bool chainColorApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto id = detail::signedInteger(p.at("id"));
        const auto& color = p.at("color");
        if (!c.db.tableExists("device_chain_colors"))
            throw std::runtime_error("This song format does not store chain colours.");
        SQLite::Statement owner(c.db, "SELECT 1 FROM device_chains c JOIN devices d ON d.id=c.parent_device_id "
                                     "WHERE c.id=? AND d.is_rack=1");
        owner.bind(1, id);
        if (!owner.executeStep()) throw std::runtime_error("Choose a chain in a rack.");
        if (color.is_null()) {
            SQLite::Statement clear(c.db, "DELETE FROM device_chain_colors WHERE chain_id=?");
            clear.bind(1, id);
            clear.exec();
        } else {
            SQLite::Statement set(c.db, "INSERT INTO device_chain_colors(chain_id,color) VALUES(?,?) "
                                        "ON CONFLICT(chain_id) DO UPDATE SET color=excluded.color");
            set.bind(1, id);
            set.bind(2, detail::signedInteger(color));
            set.exec();
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// SC-303. An absent row means 0 dB and centre. Capture that absence so Undo
// of the first touch does not leave a new object in the project.
std::int64_t mixChainId(OpContext& c, const Payload& p) {
    if (!c.db.tableExists("rack_chain_mix"))
        throw std::runtime_error("chain volume and pan require project format 1.43");
    const auto id = detail::signedInteger(p.at("id"));
    SQLite::Statement owner(c.db, "SELECT 1 FROM device_chains c JOIN devices d ON d.id=c.parent_device_id "
                                  "WHERE c.id=? AND d.is_rack=1");
    owner.bind(1, id);
    if (!owner.executeStep()) throw std::runtime_error("no such rack chain");
    return id;
}

bool chainMixInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto id = mixChainId(c, p);
        inv = {{"id", id}};
        if (const auto row = detail::captureRow(c.db, "rack_chain_mix", "chain_id", id))
            inv["row"] = *row;
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool chainMixRestore(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto id = mixChainId(c, p);
        if (!p.contains("row")) {
            SQLite::Statement erase(c.db, "DELETE FROM rack_chain_mix WHERE chain_id=?");
            erase.bind(1, id);
            erase.exec();
        } else {
            const auto& row = p.at("row");
            if (detail::signedInteger(row.at("chain_id")) != id) {
                err = "chain mix identity differs";
                return false;
            }
            const bool exists = detail::captureRow(c.db, "rack_chain_mix", "chain_id", id).has_value();
            detail::restoreRow(c.db, "rack_chain_mix", row, exists ? "chain_id" : "");
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

void captureChainColor(SQLite::Database& db, std::int64_t id, Payload& inv) {
    if (!db.tableExists("device_chain_colors")) return;
    SQLite::Statement color(db, "SELECT color FROM device_chain_colors WHERE chain_id=?");
    color.bind(1, id);
    if (color.executeStep()) inv["color"] = color.getColumn(0).getInt64();
}

bool chainColorInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto id = detail::signedInteger(p.at("id"));
        inv = {{"id", id}, {"color", nullptr}};
        captureChainColor(c.db, id, inv);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

template<bool volume>
bool chainMixApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto id = mixChainId(c, p);
        const auto value = p.at(volume ? "db" : "pan").get<double>();
        if (!std::isfinite(value) || (volume ? value < -150 || value > 6 : value < -1 || value > 1)) {
            err = "chain mix setting outside its range";
            return false;
        }
        SQLite::Statement write(c.db, volume
            ? "INSERT INTO rack_chain_mix(chain_id,volume_db) VALUES(?,?) "
              "ON CONFLICT(chain_id) DO UPDATE SET volume_db=excluded.volume_db"
            : "INSERT INTO rack_chain_mix(chain_id,pan) VALUES(?,?) "
              "ON CONFLICT(chain_id) DO UPDATE SET pan=excluded.pan");
        write.bind(1, id);
        write.bind(2, value);
        write.exec();
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// SC-295. Capture public op fields for both directions, so replay and Undo
// have the same ownership and range checks as the original edit.
struct DrumBranch {
    std::int64_t rack;
    bool isReturn;
};

DrumBranch drumBranch(SQLite::Database& db, std::int64_t chain) {
    SQLite::Statement row(db, "SELECT d.id,m.is_return FROM rack_drum_chains m "
                              "JOIN device_chains c ON c.id=m.chain_id JOIN devices d ON d.id=c.parent_device_id "
                              "WHERE m.chain_id=? AND d.is_rack=1 AND d.rack_kind='drum'");
    row.bind(1, chain);
    if (!row.executeStep()) throw std::runtime_error("No such Drum Rack chain.");
    return {row.getColumn(0).getInt64(), row.getColumn(1).getInt() != 0};
}

bool drumMappingInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto id = detail::signedInteger(p.at("id"));
        const auto row = detail::captureRow(c.db, "rack_drum_chains", "chain_id", id);
        if (!row || row->at("is_return") != 0) throw std::runtime_error("Choose a drum chain to change its note.");
        inv = {{"id", id}};
        if (!row->at("receive_note").is_null()) inv["receive"] = row->at("receive_note");
        if (!row->at("play_note").is_null()) inv["play"] = row->at("play_note");
        if (!row->at("choke_group").is_null()) inv["choke"] = row->at("choke_group");
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool drumMappingApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto id = detail::signedInteger(p.at("id"));
        if (drumBranch(c.db, id).isReturn) throw std::runtime_error("A return cannot receive MIDI notes.");
        SQLite::Statement write(c.db, "UPDATE rack_drum_chains SET receive_note=?,play_note=?,choke_group=? "
                                      "WHERE chain_id=? AND is_return=0");
        int index = 1;
        for (const auto* key : {"receive","play","choke"}) {
            if (p.contains(key)) write.bind(index, detail::signedInteger(p.at(key)));
            else write.bind(index);
            ++index;
        }
        write.bind(4, id);
        if (write.exec() != 1) throw std::runtime_error("The drum chain changed.");
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool drumSendInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto id = detail::signedInteger(p.at("id"));
        inv = {{"id", id}};
        if (const auto row = detail::captureRow(c.db, "rack_chain_sends", "id", id)) {
            inv["chain"] = row->at("chain_id");
            inv["db"] = row->at("gain_db");
            if (!row->at("return_chain_id").is_null()) inv["returnChain"] = row->at("return_chain_id");
            if (!row->at("return_track_id").is_null()) inv["returnTrack"] = row->at("return_track_id");
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool drumSendApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto id = detail::signedInteger(p.at("id"));
        if (id <= 0) throw std::runtime_error("Invalid drum send ID.");
        if (p.size() == 1) {
            SQLite::Statement erase(c.db, "DELETE FROM rack_chain_sends WHERE id=?");
            erase.bind(1, id);
            if (erase.exec() != 1) throw std::runtime_error("No such drum send.");
            return true;
        }
        const auto chain = detail::signedInteger(p.at("chain"));
        const auto source = drumBranch(c.db, chain);
        const auto dbValue = p.at("db").get<double>();
        if (!std::isfinite(dbValue) || dbValue < -150.0 || dbValue > 6.0)
            throw std::runtime_error("Drum send gain outside its range.");
        if (p.contains("returnTrack") != source.isReturn || p.contains("returnChain") == source.isReturn)
            throw std::runtime_error("Choose one destination for this drum send.");
        const auto target = detail::signedInteger(p.at(source.isReturn ? "returnTrack" : "returnChain"));
        if (source.isReturn) {
            SQLite::Statement valid(c.db, "SELECT 1 FROM tracks WHERE id=? AND kind='return' AND "
                                          "NOT EXISTS(SELECT 1 FROM rack_chain_sends WHERE chain_id=? AND id<>?)");
            valid.bind(1, target);
            valid.bind(2, chain);
            valid.bind(3, id);
            if (!valid.executeStep()) throw std::runtime_error("A drum return has one song return destination.");
        } else {
            const auto destination = drumBranch(c.db, target);
            if (!destination.isReturn || source.rack != destination.rack)
                throw std::runtime_error("Choose a return in the same Drum Rack.");
        }
        SQLite::Statement write(c.db, "INSERT INTO rack_chain_sends(id,chain_id,return_chain_id,return_track_id,gain_db) "
                                      "VALUES(?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET "
                                      "return_chain_id=excluded.return_chain_id,return_track_id=excluded.return_track_id,"
                                      "gain_db=excluded.gain_db WHERE chain_id=excluded.chain_id");
        write.bind(1, id);
        write.bind(2, chain);
        if (source.isReturn) { write.bind(3); write.bind(4, target); }
        else { write.bind(3, target); write.bind(4); }
        write.bind(5, dbValue);
        if (write.exec() != 1) throw std::runtime_error("The send belongs to another chain.");
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

void createDrumMapping(SQLite::Database& db, std::int64_t id, const Payload& mapping) {
    if (!db.tableExists("rack_drum_chains"))
        throw std::runtime_error("Drum Rack mappings require song format 1.44.");
    SQLite::Statement parent(db, "SELECT d.id FROM device_chains c JOIN devices d ON d.id=c.parent_device_id "
                                 "WHERE c.id=? AND d.is_rack=1 AND d.rack_kind='drum'");
    parent.bind(1, id);
    if (!parent.executeStep()) throw std::runtime_error("A drum mapping needs a Drum Rack.");
    if (!mapping.is_object()) throw std::runtime_error("Invalid drum mapping.");
    for (const auto& [key, value] : mapping.items()) {
        if (key == "return" && value.is_boolean()) continue;
        if (key != "receive" && key != "play" && key != "choke")
            throw std::runtime_error("Invalid drum mapping field.");
    }
    const bool isReturn = mapping.value("return", false);
    if (isReturn) {
        SQLite::Statement count(db, "SELECT count(*) FROM rack_drum_chains m JOIN device_chains c ON c.id=m.chain_id "
                                    "WHERE c.parent_device_id=? AND m.is_return=1");
        count.bind(1, parent.getColumn(0).getInt64());
        if (count.executeStep() && count.getColumn(0).getInt() >= 6)
            throw std::runtime_error("A Drum Rack has at most six returns.");
    }
    SQLite::Statement add(db, "INSERT INTO rack_drum_chains(chain_id,receive_note,play_note,choke_group,is_return) "
                              "VALUES(?,?,?,?,?)");
    add.bind(1, id);
    const auto bind = [&](int index, const char* field) {
        if (mapping.contains(field) && !mapping.at(field).is_null())
            add.bind(index, detail::signedInteger(mapping.at(field)));
        else add.bind(index);
    };
    bind(2, "receive");
    bind(3, "play");
    bind(4, "choke");
    add.bind(5, isReturn ? 1 : 0);
    add.exec();
}

bool chainCreateApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        if (p.contains("contents")) {
            if (!c.replay || !c.replay->asInverse || c.replay->opType != "chain.delete")
                throw std::runtime_error("chain contents require a delete inverse");
            detail::restoreChain(c.db, id, p.at("contents"));
            return true;
        }
        if (!c.replay && p.contains("device") && !p.at("device").is_null()) {
            SQLite::Statement parent(c.db, "SELECT is_rack FROM devices WHERE id=?");
            parent.bind(1, detail::signedInteger(p.at("device")));
            if (!parent.executeStep() || parent.getColumn(0).getInt() == 0)
                throw std::runtime_error("a child chain needs an existing rack device");
        }
        SQLite::Statement st(c.db,
            "INSERT INTO device_chains(id, parent_device_id, track_id, ord, name, muted, soloed, "
            "key_zone, vel_zone, chain_zone) VALUES (?,?,?,?,?,?,?,?,?,?)");
        st.bind(1, id);
        if (p.contains("device") && !p.at("device").is_null())
            st.bind(2, p.at("device").get<std::int64_t>());
        else
            st.bind(2);
        if (p.contains("track") && !p.at("track").is_null())
            st.bind(3, p.at("track").get<std::int64_t>());
        else
            st.bind(3);
        st.bind(4, static_cast<std::int64_t>(p.value("ord", std::int64_t{0})));
        st.bind(5, p.value("name", std::string{}));
        st.bind(6, p.value("muted", false) ? 1 : 0);
        st.bind(7, p.value("soloed", false) ? 1 : 0);
        int column = 8;
        for (const auto *key : {"keyZone", "velZone", "chainZone"}) {
            const auto zone = p.find(key);
            if (zone != p.end() && !zone->is_null()) {
                std::array<std::uint8_t, 4> bytes{};
                if (!zone->is_array() || zone->size() != bytes.size())
                    throw std::runtime_error("A chain zone needs four bytes");
                for (std::size_t i = 0; i < bytes.size(); ++i) {
                    const auto value = detail::signedInteger(zone->at(i));
                    if (value < 0 || value > 255) throw std::runtime_error("Invalid chain zone byte");
                    bytes[i] = static_cast<std::uint8_t>(value);
                }
                st.bind(column, bytes.data(), static_cast<int>(bytes.size()));
            }
            ++column;
        }
        st.exec();
        if (p.contains("drum")) createDrumMapping(c.db, id, p.at("drum"));
        if (p.contains("color") && !p.at("color").is_null() && !chainColorApply(c, p, err))
            return false;
        if (p.contains("mix") && !chainMixRestore(c, {{"id", p.at("id")}, {"row", p.at("mix")}}, err))
            return false;
        if (p.contains("_note") && !infoSetApply(c, {{"kind", "chain"}, {"id", p.at("id")}, {"text", p.at("_note")},
                                                     {"_row", p.at("_noteId")}}, err))
            return false;
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool chainCreateInverse(OpContext&, const Payload& p, Payload& inv, std::string& err) {
    if (!p.contains("id")) { err = "chain.create payload has no id"; return false; }
    inv = Payload::object();
    inv["id"] = p.at("id");
    return true;   // paired: chain.delete
}

std::optional<Payload> recordedDeleteInverse(const OpContext& c, std::string_view op) {
    if (!c.replay || c.replay->asInverse || c.replay->opType != op || !c.replay->hasInverse) return std::nullopt;
    std::string error;
    auto inverse = decodeFromLog(c.replay->inverse, error);
    if (!inverse || !inverse->is_object())
        throw std::runtime_error("invalid recorded delete inverse: " + error);
    return inverse;
}

bool chainDeleteApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        const auto inverse = recordedDeleteInverse(c, "chain.delete");
        const bool creation = c.replay && c.replay->asInverse && c.replay->opType == "chain.create";
        if (creation || (inverse && !inverse->contains("contents"))) {
            SQLite::Statement st(c.db, "DELETE FROM device_chains WHERE id = ?");
            st.bind(1, id);
            if (st.exec() == 0) throw std::runtime_error("no such chain");
        } else {
            detail::deleteChain(c.db, id, inverse ? &inverse->at("contents") : nullptr);
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool chainDeleteInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        inv = {{"id", id}, {"contents", detail::captureChain(c.db, id, detail::kRackUndoLimitBytes)}};
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// ADR-0154: the panel's rows, written and captured for device.setPanel and
// for device.insert / device.remove's undo.
namespace {

void writePanel(OpContext& c, std::int64_t dev, const Payload& params) {
    SQLite::Statement del(c.db, "DELETE FROM device_panels WHERE device_id = ?");
    del.bind(1, dev);
    del.exec();   // its parameter rows cascade
    if (params.is_null()) return;
    if (!params.is_array()) throw std::runtime_error("'params' must be an array or null");
    SQLite::Statement mk(c.db, "INSERT INTO device_panels(device_id) VALUES (?)");
    mk.bind(1, dev);
    mk.exec();
    SQLite::Statement row(c.db,
        "INSERT INTO device_panel_params(device_id, ord, param_id) VALUES (?,?,?)");
    std::int64_t ord = 0;
    for (const auto& id : params) {
        row.bind(1, dev);
        row.bind(2, ord++);
        row.bind(3, id.get<std::string>());
        row.exec();
        row.reset();
    }
}

Payload capturePanel(OpContext& c, std::int64_t dev) {
    SQLite::Statement has(c.db, "SELECT 1 FROM device_panels WHERE device_id = ?");
    has.bind(1, dev);
    if (!has.executeStep()) return nullptr;
    Payload out = Payload::array();
    SQLite::Statement st(c.db,
        "SELECT param_id FROM device_panel_params WHERE device_id = ? ORDER BY ord");
    st.bind(1, dev);
    while (st.executeStep()) out.push_back(st.getColumn(0).getString());
    return out;
}


// SC-326: absence of the table means an older song. Never accept an
// assignment that cannot be recalled, or turn a default panel into a list.
Payload captureAxes(OpContext& c, std::int64_t dev) {
    if (!c.db.tableExists("device_panel_axes")) return nullptr;
    SQLite::Statement q(c.db, "SELECT x_param_id,y_param_id FROM device_panel_axes WHERE device_id=?");
    q.bind(1, dev);
    if (!q.executeStep()) return nullptr;
    panel::Axes axes;
    for (int i = 0; i < 2; ++i)
        if (!q.getColumn(i).isNull()) axes[static_cast<std::size_t>(i)] = q.getColumn(i).getString();
    return panel::encodeAxes(axes);
}

void writeAxes(OpContext& c, std::int64_t dev, const Payload& encoded, const Payload& params, bool prune) {
    auto axes = panel::readAxes(encoded);
    if (!params.is_null())
        for (auto& id : axes)
            if (!id.empty() && std::find(params.begin(), params.end(), id) == params.end()) {
                if (!prune) throw std::runtime_error("The X-Y parameter is missing from the plug-in panel");
                id.clear();
            }
    if (!c.db.tableExists("device_panel_axes")) {
        if (axes != panel::Axes{}) throw std::runtime_error("This project version cannot save plug-in X-Y assignments");
        return;
    }
    SQLite::Statement del(c.db, "DELETE FROM device_panel_axes WHERE device_id=?");
    del.bind(1, dev);
    del.exec();
    if (axes == panel::Axes{}) return;
    SQLite::Statement hosted(c.db,
        "SELECT 1 FROM devices d JOIN plugin_refs r ON r.id=d.plugin_ref_id "
        "WHERE d.id=? AND d.is_rack=0 AND r.format<>'internal'");
    hosted.bind(1, dev);
    if (!hosted.executeStep()) throw std::runtime_error("Only hosted plug-ins can have X-Y assignments");
    SQLite::Statement save(c.db,
        "INSERT INTO device_panel_axes(device_id,x_param_id,y_param_id) VALUES (?,?,?)");
    save.bind(1, dev);
    for (int i = 0; i < 2; ++i) {
        const auto& id = axes[static_cast<std::size_t>(i)];
        if (id.empty()) save.bind(2+i);
        else save.bind(2+i, id);
    }
    save.exec();
}

}  // namespace

// --- device.insert / device.remove -----------------------------------------

// SC-635. Older songs store the automatic name (including the return letters).
// Compare before the chain edit, then follow its first device in the same
// transaction. The inverse device edit follows the identical rule.
struct ReturnDeviceName {
    std::int64_t track{};
    std::string prefix;

    static std::string first(SQLite::Database& db, std::int64_t trackId) {
        SQLite::Statement device(db,
            "SELECT COALESCE(NULLIF(d.name,''),p.name,'Return') FROM device_chains c "
            "JOIN devices d ON d.chain_id=c.id LEFT JOIN plugin_refs p ON p.id=d.plugin_ref_id "
            "WHERE c.track_id=? ORDER BY c.ord,c.id,d.ord,d.id LIMIT 1");
        device.bind(1, trackId);
        return device.executeStep() ? device.getColumn(0).getString() : "Return";
    }

    ReturnDeviceName(SQLite::Database& db, std::int64_t chain, std::int64_t device = 0) {
        SQLite::Statement row(db, "SELECT t.id,t.name,t.parent_id FROM tracks t JOIN device_chains c ON c.track_id=t.id "
            "WHERE t.kind='return' AND c.id=COALESCE(?,(SELECT chain_id FROM devices WHERE id=?))");
        if (device != 0) row.bind(1); else row.bind(1, chain);
        row.bind(2, device);
        if (!row.executeStep()) return;
        const auto id = row.getColumn(0).getInt64();
        const auto name = row.getColumn(1).getString();
        const auto previous = first(db, id);
        if (!name.ends_with(previous)) return;
        prefix = name.substr(0, name.size() - previous.size());
        const auto upper = [](char ch) { return ch >= 'A' && ch <= 'Z'; };
        if (prefix.empty() || (prefix.size() == 2 && upper(prefix[0]) && prefix[1] == ' ') ||
            (!row.getColumn(2).isNull() && prefix.size() == 3 && upper(prefix[0]) && upper(prefix[1]) && prefix[2] == ' '))
            track = id;
    }

    void follow(SQLite::Database& db) const {
        if (track == 0) return;
        SQLite::Statement update(db, "UPDATE tracks SET name=? WHERE id=? AND name<>?1");
        update.bind(1, prefix + first(db, track));
        update.bind(2, track);
        update.exec();
    }
};

int renameDevice(SQLite::Database& db, std::int64_t id, SQLite::Statement& update) {
    const ReturnDeviceName title(db, 0, id);
    const int changed = update.exec();
    if (changed != 0) title.follow(db);
    return changed;
}

void requireDeviceMoveDestination(SQLite::Database& db, std::int64_t device, std::int64_t chain) {
    // UNION visits each chain once, including in a malformed cyclic project.
    SQLite::Statement ancestors(db,
        "WITH RECURSIVE ancestry(id) AS ("
        "SELECT id FROM device_chains WHERE id=? "
        "UNION SELECT parent.chain_id FROM ancestry a "
        "JOIN device_chains c ON c.id=a.id JOIN devices parent ON parent.id=c.parent_device_id AND parent.is_rack=1"
        ") SELECT COALESCE(MAX(c.parent_device_id=?),0), COALESCE(MAX(c.track_id IS NOT NULL),0) "
        "FROM ancestry a JOIN device_chains c ON c.id=a.id");
    ancestors.bind(1, chain);
    ancestors.bind(2, device);
    ancestors.executeStep();
    if (ancestors.getColumn(0).getInt() != 0)
        throw std::runtime_error("cannot move a device into its own rack");
    if (ancestors.getColumn(1).getInt() == 0)
        throw std::runtime_error("destination chain has an ownership cycle or no valid track owner");
}

void writeDeviceZone(SQLite::Database& db, std::int64_t id, const Payload& p) {
    if (!db.tableExists("device_mpe_zones"))
        throw std::runtime_error("Plug-in MPE zones require song format 1.48.");
    SQLite::Statement plugin(db, "SELECT 1 FROM devices d JOIN plugin_refs r ON d.plugin_ref_id=r.id "
                                 "WHERE d.id=? AND r.format IN ('vst3','clap') AND d.is_rack=0");
    plugin.bind(1, id);
    if (!plugin.executeStep()) throw std::runtime_error("Choose a VST3 or CLAP device for an MPE zone.");
    if (p.contains("mpeZone") != p.contains("mpeMembers"))
        throw std::runtime_error("Choose a zone and member count together.");
    if (!p.contains("mpeZone")) {
        SQLite::Statement clear(db, "DELETE FROM device_mpe_zones WHERE device_id=?");
        clear.bind(1, id);
        clear.exec();
        return;
    }
    const auto& zone = p.at("mpeZone").get_ref<const std::string&>();
    const auto members = detail::signedInteger(p.at("mpeMembers"));
    if ((zone != "upper" && zone != "lower") || members < 1 || members > 15)
        throw std::runtime_error("Choose Lower or Upper and 1 to 15 MPE member channels.");
    SQLite::Statement write(db, "INSERT INTO device_mpe_zones(device_id,zone,members) VALUES(?,?,?) "
                                "ON CONFLICT(device_id) DO UPDATE SET zone=excluded.zone,members=excluded.members");
    write.bind(1, id);
    write.bind(2, zone);
    write.bind(3, members);
    write.exec();
}

void captureDeviceZone(SQLite::Database& db, std::int64_t id, Payload& inverse) {
    if (!db.tableExists("device_mpe_zones")) return;
    SQLite::Statement current(db, "SELECT zone,members FROM device_mpe_zones WHERE device_id=?");
    current.bind(1, id);
    if (current.executeStep()) {
        inverse["mpeZone"] = current.getColumn(0).getString();
        inverse["mpeMembers"] = current.getColumn(1).getInt();
    }
}

bool setDeviceZone(OpContext& c, const Payload& p, std::string& error) {
    try {
        writeDeviceZone(c.db, deviceInteger(p, "dev"), p);
        return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}

bool inverseDeviceZone(OpContext& c, const Payload& p, Payload& inverse, std::string& error) {
    try {
        const auto id = deviceInteger(p, "dev");
        inverse = {{"dev", id}};
        captureDeviceZone(c.db, id, inverse);
        return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}

// An instrument takes over the track's MIDI stream. Preserve the exact
// outgoing routes for Undo, including a hardware port's channel map (SC-277).
Payload instrumentOutputs(SQLite::Database& db, const Payload& p) {
    const Payload* device = &p;
    const bool image = p.contains("contents");
    if (image) {
        const auto& entries = p.at("contents").at("rows");
        const auto root = std::find_if(entries.begin(), entries.end(), [&](const auto& row) {
            return row.at("table") == "devices" && row.at("key").at("id") == p.at("id");
        });
        if (root == entries.end()) return {};
        device = &root->at("before");
    }
    const auto rack = device->find(image ? "rack_kind" : "rackKind");
    if (rack == device->end() || (*rack != "instrument" && *rack != "drum")) {
        const auto ref = device->find(image ? "plugin_ref_id" : "ref");
        if (ref == device->end() || ref->is_null()) return {};
        SQLite::Statement plugin(db, "SELECT 1 FROM plugin_refs WHERE id=? AND subtype='instrument'");
        plugin.bind(1, detail::signedInteger(*ref));
        if (!plugin.executeStep()) return {};
    }
    const auto track = detail::deviceChainOwner(db, deviceInteger(*device, image ? "chain_id" : "chain"));
    Payload outputs;
    if (hasMidiDestination(db, track))
        outputs["internal"] = *detail::captureRow(db, "midi_track_outputs", "track_id", track);
    SQLite::Statement routes(db, "SELECT id,channel_map FROM routing WHERE src_kind='track' AND src_id=? "
                                 "AND dst_kind='hw_out' AND dst_id=0 AND kind='main' AND channel_map IS NOT NULL ORDER BY id");
    routes.bind(1, track);
    while (routes.executeStep()) {
        const auto map = routes.getColumn(1);
        if (!rows::decodeMidiOutput({static_cast<const std::byte*>(map.getBlob()), static_cast<std::size_t>(map.getBytes())}))
            continue;
        const std::int64_t id = routes.getColumn(0).getInt64();
        outputs["hardware"].push_back({{"route", *detail::captureRow(db, "routing", "id", id)},
                                        {"contents", detail::captureRouting(db, std::span{&id, 1}).front()}});
    }
    return outputs;
}

void clearInstrumentOutputs(OpContext& c, const Payload& p) {
    // Replaying an older insertion or undoing a removal keeps its original semantics.
    const auto recorded = recordedDeleteInverse(c, "device.insert");
    if (c.replay && (!recorded || !recorded->contains("_midiTo"))) return;
    const auto outputs = instrumentOutputs(c.db, p);
    if (recorded && recorded->at("_midiTo") != outputs)
        throw std::runtime_error("MIDI outputs no longer match the recorded instrument insertion");
    if (outputs.contains("internal")) {
        SQLite::Statement clear(c.db, "DELETE FROM midi_track_outputs WHERE track_id=?");
        clear.bind(1, detail::signedInteger(outputs.at("internal").at("track_id")));
        clear.exec();
    }
    if (outputs.contains("hardware"))
        for (const auto& item : outputs.at("hardware")) {
            const auto id = detail::signedInteger(item.at("route").at("id"));
            detail::deleteRouting(c.db, std::span{&id, 1});
        }
}

bool deviceInsertApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto id = deviceInteger(p,"id");
        const auto chain = deviceInteger(p, "chain");
        const ReturnDeviceName title(c.db, chain);
        clearInstrumentOutputs(c, p);
        if (p.contains("contents")) {
            detail::restoreDevice(c.db, id, p.at("contents"));
            if (!c.replay) {
                // The captured device can carry a different chain from the outer request.
                SQLite::Statement restored(c.db, "SELECT chain_id FROM devices WHERE id=?");
                restored.bind(1, id);
                if (!restored.executeStep()) throw std::runtime_error("restored device is missing");
                detail::requireDeviceInsertTrack(c.db,
                    detail::deviceChainOwner(c.db, restored.getColumn(0).getInt64()));
            }
            title.follow(c.db);
            return true;
        }
        if (!c.replay) detail::requireDeviceInsertTrack(c.db, detail::deviceChainOwner(c.db, chain));
        SQLite::Statement st(c.db,
            "INSERT INTO devices(id, chain_id, ord, plugin_ref_id, name, enabled, "
            "is_rack, preset_name, latency_samples, always_process, missing, rack_kind, remote_host_id) "
            "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)");
        st.bind(1, id);
        st.bind(2, chain);
        st.bind(3, deviceInteger(p,"ord"));
        if (p.contains("ref") && !p.at("ref").is_null())
            st.bind(4, deviceInteger(p,"ref"));
        else
            st.bind(4);
        st.bind(5, p.value("name", std::string{}));
        st.bind(6, p.value("enabled", true) ? 1 : 0);
        st.bind(7, p.value("rack", false) ? 1 : 0);
        st.bind(8, p.value("preset", std::string{}));
        st.bind(9, deviceInteger(p,"latency"));
        st.bind(10, p.value("always", false) ? 1 : 0);
        // ADR-0011: a device whose plugin did not load is inserted MISSING
        // rather than not inserted. The flag travels so that undoing the
        // removal of a placeholder restores a placeholder, not a device that
        // claims to have loaded.
        st.bind(11, p.value("missing", false) ? 1 : 0);
        if(p.contains("rackKind") && !p.at("rackKind").is_null())st.bind(12,p.at("rackKind").get<std::string>());
        else st.bind(12);
        if(p.contains("remoteHost") && !p.at("remoteHost").is_null())st.bind(13,deviceInteger(p,"remoteHost"));
        else st.bind(13);
        st.exec();

        if (p.contains("params")) replayParams(c, id, p.at("params"));
        if (p.contains("state"))  replayState(c, id, p.at("state"));
        // ADR-0154: the panel travels with the device too.
        if (p.contains("panel") && !p.at("panel").is_null()) writePanel(c, id, p.at("panel"));
        if (p.contains("mpeZone") || p.contains("mpeMembers")) writeDeviceZone(c.db, id, p);
        if (p.contains("axes"))
            writeAxes(c, id, p.at("axes"), p.contains("panel") ? p.at("panel") : Payload(nullptr), false);
        // ADR-0149: the route travels with the device, so undoing a removal
        // plays it the way it played, and a new device takes the registry's
        // default through here, once.
        if (p.contains("route") && !p.at("route").is_null()) {
            SQLite::Statement r(c.db,
                "INSERT INTO device_expression_routes(device_id, route) VALUES (?,?)");
            r.bind(1, id);
            r.bind(2, p.at("route").get<std::string>());
            r.exec();
        }
        title.follow(c.db);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool deviceInsertInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    if (!p.contains("id")) { err = "device.insert payload has no id"; return false; }
    try {
        inv = {{"id", p.at("id")}};
        auto outputs = instrumentOutputs(c.db, p);
        if (!outputs.empty()) inv["_midiTo"] = std::move(outputs);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool deviceRemoveApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        const ReturnDeviceName title(c.db, 0, id);
        const auto inverse = recordedDeleteInverse(c, "device.remove");
        const auto* expected = inverse && detail::isRackUndoPacket(*inverse) ? &inverse->at("contents") : nullptr;
        detail::deleteDevice(c.db, id, expected);
        if (p.contains("_midiTo")) {
            if (!c.replay || !c.replay->asInverse || c.replay->opType != "device.insert")
                throw std::runtime_error("MIDI output restoration requires an instrument insertion inverse");
            const auto& outputs = p.at("_midiTo");
            if (outputs.contains("internal"))
                detail::restoreRow(c.db, "midi_track_outputs", outputs.at("internal"));
            if (outputs.contains("hardware"))
                for (const auto& item : outputs.at("hardware"))
                    detail::restoreRouting(c.db, item.at("route"), item.at("contents"));
        }
        title.follow(c.db);
        return true;
    }
    catch(const std::exception& e){err=e.what();return false;}
}

bool captureDeviceSettings(OpContext& c, const Payload& p, Payload& inv, std::string& err, bool removing) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        SQLite::Statement st(c.db,
            "SELECT chain_id, ord, plugin_ref_id, name, enabled, is_rack, "
            "preset_name, latency_samples, always_process, missing, rack_kind, remote_host_id, "
            "EXISTS(SELECT 1 FROM device_chains WHERE parent_device_id=devices.id) "
            "FROM devices WHERE id = ?");
        st.bind(1, id);
        if (!st.executeStep()) { err = "no such device to capture"; return false; }

        if (removing && (st.getColumn(5).getInt() != 0 || st.getColumn(12).getInt() != 0)) {
            // Rack history restores the typed image. Avoid duplicating large
            // root parameter and state rows in the legacy flat packet.
            inv = {{"id", id}, {"chain", st.getColumn(0).getInt64()},
                   {"contents", detail::captureDevice(c.db, id, detail::kRackUndoLimitBytes)}};
            return true;
        }

        inv = Payload::object();
        inv["id"]    = id;
        if (removing) inv["contents"] = detail::captureDevice(c.db,id);
        inv["chain"] = st.getColumn(0).getInt64();
        inv["ord"]   = st.getColumn(1).getInt64();
        if (st.getColumn(2).isNull()) inv["ref"] = nullptr;
        else                          inv["ref"] = st.getColumn(2).getInt64();
        inv["name"]    = st.getColumn(3).getString();
        inv["enabled"] = st.getColumn(4).getInt() != 0;
        inv["rack"]    = st.getColumn(5).getInt() != 0;
        inv["preset"]  = st.getColumn(6).getString();
        inv["latency"] = st.getColumn(7).getInt64();
        inv["always"]  = st.getColumn(8).getInt() != 0;
        inv["missing"] = st.getColumn(9).getInt() != 0;
        inv["rackKind"]=st.getColumn(10).isNull()?Payload{}:Payload(st.getColumn(10).getString());
        inv["remoteHost"]=st.getColumn(11).isNull()?Payload{}:Payload(st.getColumn(11).getInt64());

        // The part that makes undoing a delete actually restore the device
        // rather than a device with that name. Without these the plugin comes
        // back at its factory defaults and the user's sound is gone -- which
        // looks like the undo worked.
        inv["params"] = captureParams(c, id);
        inv["state"]  = captureState(c, id);
        // The panel and the route cascade with the device like the rows above
        // (ADR-0154, ADR-0149).
        {
            const Payload panel = capturePanel(c, id);
            if (!panel.is_null()) inv["panel"] = panel;
            const auto axes = captureAxes(c, id);
            if (!axes.is_null()) inv["axes"] = axes;
        }
        SQLite::Statement r(c.db,
            "SELECT route FROM device_expression_routes WHERE device_id = ?");
        r.bind(1, id);
        if (r.executeStep()) inv["route"] = r.getColumn(0).getString();
        captureDeviceZone(c.db, id, inv);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool deviceRemoveInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    return captureDeviceSettings(c, p, inv, err, true);
}

// --- device.move ------------------------------------------------------------

// A plug-in output belongs to a specific device, unlike ordinary track taps.
// Record the receivers in the inverse so old moves replay without changing routes.
Payload movedPluginOutputs(OpContext& c, std::int64_t device, std::int64_t chain) {
    auto changes = Payload::array();
    if (!hasTrackAudioInputStorage(c.store)) return changes;
    SQLite::Statement routes(c.db,
        "SELECT i.track_id,i.source_track_id,t.id,t.kind FROM track_inputs i "
        "JOIN devices d ON d.id=i.source_device_id "
        "JOIN device_chains dest ON dest.id=? LEFT JOIN tracks t ON t.id=dest.track_id "
        "WHERE i.tap='plugin_output' AND i.source_device_id=? AND d.chain_id<>dest.id ORDER BY i.track_id");
    routes.bind(1, chain);
    routes.bind(2, device);
    while (routes.executeStep()) {
        const auto receiver = routes.getColumn(0).getInt64();
        const auto from = routes.getColumn(1).getInt64();
        if (routes.getColumn(2).isNull() || !supportsTrackAudioInputSource(routes.getColumn(3).getString()))
            throw std::runtime_error("Disconnect the plug-in outputs before moving this device into a rack or non-source track.");
        const auto to = routes.getColumn(2).getInt64();
        if (receiver == to)
            throw std::runtime_error("A device cannot move onto a track recording its own output.");
        if (from != to) changes.push_back({{"receiver", receiver}, {"from", from}, {"to", to}});
    }
    return changes;
}

bool isUpstreamDeviceOnTrack(const rows::Model& model, const engine::DeviceLayout& layout,
                             std::int64_t track, std::int64_t keyDevice, std::int64_t movedDevice) {
    const auto* moved = layout.device(movedDevice);
    const auto* current = layout.device(keyDevice);
    if (!moved || !current) return false;
    std::unordered_map<std::int64_t, const rows::DeviceChain*> chainById;
    chainById.reserve(model.deviceChains.size());
    for (const auto& chain : model.deviceChains) chainById.emplace(chain.id, &chain);
    std::size_t hops = 0;
    while (current && hops++ <= model.deviceChains.size()) {
        const auto it = chainById.find(current->chainId);
        if (it == chainById.end()) return false;
        if (it->second->trackId && *it->second->trackId == track) break;
        if (!it->second->parentDeviceId) return false;
        current = layout.device(*it->second->parentDeviceId);
    }
    if (!current) return false;
    if (current->id == moved->id) return true;
    if (current->chainId == moved->chainId) return current->ord < moved->ord;
    for (const auto* chain : layout.trackChains(track)) {
        if (chain->id == current->chainId) return true;
        if (chain->id == moved->chainId) return false;
    }
    return false;
}

void requireNoPluginOutputFeedback(const Store& store, std::int64_t device, const Payload& routes) {
    const auto to = detail::signedInteger(routes.front().at("to"));
    const auto model = rows::readModel(store);
    const auto plan = engine::planGraph(model);
    const engine::DeviceLayout layout(model);
    std::unordered_map<std::int64_t, std::vector<std::int64_t>> outgoing;
    for (const auto& edge : plan.edges) {
        if (edge.feedback || edge.from >= plan.nodes.size() || edge.to >= plan.nodes.size()) continue;
        const auto src = plan.nodes[edge.from].trackId;
        const auto dst = plan.nodes[edge.to].trackId;
        if (edge.keyDevice == 0 || dst != to ||
            isUpstreamDeviceOnTrack(model, layout, to, edge.keyDevice, device))
            outgoing[src].push_back(dst);
    }
    for (const auto& [receiver, input] : plan.trackInputs)
        outgoing[input.sourceTrack].push_back(receiver);
    for (const auto& track : model.tracks)
        if (track.midiTrackOutput) outgoing[track.id].push_back(track.midiTrackOutput->destination);
    for (const auto& chain : model.deviceChains) {
        const auto owner = chain.trackId ? chain.trackId
            : chain.parentDeviceId ? layout.trackOf(*chain.parentDeviceId) : std::nullopt;
        if (!owner) continue;
        for (const auto& send : chain.drumSends)
            if (send.returnTrack) outgoing[*owner].push_back(*send.returnTrack);
    }
    std::vector<std::int64_t> stack;
    std::set<std::int64_t> seen;
    for (const auto& route : routes) {
        const auto receiver = detail::signedInteger(route.at("receiver"));
        if (seen.insert(receiver).second) stack.push_back(receiver);
    }
    while (!stack.empty()) {
        const auto current = stack.back();
        stack.pop_back();
        if (current == to)
            throw std::runtime_error("Moving this device here would close a feedback loop with its plug-in output.");
        if (const auto it = outgoing.find(current); it != outgoing.end()) {
            for (const auto next : it->second)
                if (seen.insert(next).second) stack.push_back(next);
        }
    }
}

bool deviceMoveApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto id = deviceInteger(p, "id");
        const auto chain = deviceInteger(p, "chain");
        // Replay also covers old cyclic moves and the edits that repaired them.
        if (!c.replay) requireDeviceMoveDestination(c.db, id, chain);
        const bool undo = c.replay && c.replay->asInverse;
        Payload routes;
        if (!c.replay) routes = movedPluginOutputs(c, id, chain);
        else if (undo) routes = p.value("_pluginOutputs", Payload::array());
        else if (c.replay->hasInverse && hasTrackAudioInputStorage(c.store)) {
            if (const auto recorded = recordedRoutingInverse(c, "device.move"))
                routes = recorded->value("_pluginOutputs", Payload::array());
        }
        const ReturnDeviceName source(c.db, 0, id);
        const ReturnDeviceName destination(c.db, chain);
        SQLite::Statement st(c.db,
            "UPDATE devices SET chain_id = ?, ord = ? WHERE id = ?");
        st.bind(1, chain);
        st.bind(2, p.at("ord").get<std::int64_t>());
        st.bind(3, id);
        if (st.exec() == 0) { err = "no such device"; return false; }
        for (const auto& route : routes) {
            SQLite::Statement update(c.db, "UPDATE track_inputs SET source_track_id=? WHERE track_id=? "
                "AND tap='plugin_output' AND source_device_id=? AND source_track_id=?");
            update.bind(1, detail::signedInteger(route.at(undo ? "from" : "to")));
            update.bind(2, detail::signedInteger(route.at("receiver")));
            update.bind(3, id);
            update.bind(4, detail::signedInteger(route.at(undo ? "to" : "from")));
            if (update.exec() != 1) throw std::runtime_error("The plug-in output route changed before the move.");
        }
        if (!c.replay && !routes.empty()) requireNoPluginOutputFeedback(c.store, id, routes);
        source.follow(c.db);
        if (source.track != destination.track) destination.follow(c.db);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool deviceMoveInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto id = p.at("id").get<std::int64_t>();
        SQLite::Statement st(c.db, "SELECT chain_id, ord FROM devices WHERE id = ?");
        st.bind(1, id);
        if (!st.executeStep()) { err = "no such device to capture"; return false; }
        inv = Payload::object();
        inv["id"]    = id;
        inv["chain"] = st.getColumn(0).getInt64();
        inv["ord"]   = st.getColumn(1).getInt64();
        auto routes = movedPluginOutputs(c, id, deviceInteger(p, "chain"));
        if (!routes.empty()) inv["_pluginOutputs"] = std::move(routes);
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// --- device.setParam --------------------------------------------------------

bool deviceSetParamApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto dev   = p.at("dev").get<std::int64_t>();
        const auto param = p.at("param").get<std::string>();

        // Presence is required even though the validator cannot say so: a
        // payload that simply forgot `norm` must not read as "delete it".
        if (!p.contains("norm")) {
            err = "device.setParam needs a 'norm' key; use null to clear";
            return false;
        }

        // Absence. See the header comment: this is the branch that makes the
        // inverse byte-exact when the parameter had never been touched.
        if (p.at("norm").is_null()) {
            SQLite::Statement del(c.db,
                "DELETE FROM plugin_params WHERE device_id = ? AND param_id = ?");
            del.bind(1, dev);
            del.bind(2, param);
            del.exec();
            return true;
        }

        // An UPSERT on the natural key, which is what ADR-0057 bought. `name`,
        // `unit` and `flags` are DECLARATION and are not touched here: they
        // come from reading the plugin, and a knob movement is not new
        // information about what the knob is called. On a first write they
        // take their column defaults.
        SQLite::Statement st(c.db,
            "INSERT INTO plugin_params(device_id, param_id, normalized_value, "
            "real_value, display) VALUES (?,?,?,?,?) "
            "ON CONFLICT(device_id, param_id) DO UPDATE SET "
            "normalized_value = excluded.normalized_value, "
            "real_value = excluded.real_value, "
            "display = excluded.display");
        st.bind(1, dev);
        st.bind(2, param);
        st.bind(3, p.at("norm").get<double>());
        // NULL rather than 0.0 when the device cannot give a real value. VST3
        // exposes one only as a display string, so this column is genuinely
        // absent for most VST3 parameters -- and a 0.0 there would read as
        // "this parameter is at zero Hz" (ADR-0057).
        if (p.contains("real") && !p.at("real").is_null())
            st.bind(4, p.at("real").get<double>());
        else
            st.bind(4);
        st.bind(5, p.value("display", std::string{}));
        st.exec();
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool deviceSetParamInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto dev   = p.at("dev").get<std::int64_t>();
        const auto param = p.at("param").get<std::string>();

        inv = Payload::object();
        inv["dev"]   = dev;
        inv["param"] = param;

        SQLite::Statement st(c.db,
            "SELECT normalized_value, real_value, display FROM plugin_params "
            "WHERE device_id = ? AND param_id = ?");
        st.bind(1, dev);
        st.bind(2, param);
        if (!st.executeStep()) {
            // There was no row. The inverse of creating one is removing it,
            // and `norm: null` is how this op says that.
            inv["norm"] = nullptr;
            return true;
        }
        inv["norm"] = st.getColumn(0).getDouble();
        if (st.getColumn(1).isNull()) inv["real"] = nullptr;
        else                          inv["real"] = st.getColumn(1).getDouble();
        inv["display"] = st.getColumn(2).getString();
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// --- device.loadState -------------------------------------------------------

bool validateDeviceStateLiveHash(OpContext& c, const Payload& p, const char* key, std::string& err) {
    const auto field = p.find(key);
    if (field == p.end()) return true;
    const auto* hash = field->get_ptr<const std::string*>();
    if (!hash || hash->size() != 64 || !std::all_of(hash->begin(), hash->end(), [](char ch) {
            return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'); })) {
        err = std::string("device.loadState ") + key + " must be a lower-case BLAKE3 hash";
        return false;
    }
    SQLite::Statement blob(c.db, "SELECT 1 FROM state_blobs WHERE hash_blake3 = ?");
    blob.bind(1, *hash);
    if (!blob.executeStep()) {
        err = std::string("device.loadState ") + key + " references a missing state blob";
        return false;
    }
    return true;
}

bool deviceLoadStateApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto dev  = p.at("dev").get<std::int64_t>();
        const auto role = p.at("role").get<std::string>();

        if (!p.contains("hash")) {
            err = "device.loadState needs a 'hash' key; use null to clear";
            return false;
        }
        const char* liveKey = c.replay && c.replay->asInverse ? "liveHash" : "undoLiveHash";
        if (!validateDeviceStateLiveHash(c, p, liveKey, err)) return false;
        if (p.at("hash").is_null()) {
            SQLite::Statement del(c.db,
                "DELETE FROM plugin_state WHERE device_id = ? AND stream_role = ?");
            del.bind(1, dev);
            del.bind(2, role);
            del.exec();
            return true;
        }

        // Only the hash travels. The bytes are in `state_blobs`, put there by
        // whoever read them out of the plugin -- the same treatment media gets
        // (ADR-0032), and the reason an undo log does not grow with the size
        // of a sampler's embedded content. The foreign key refuses a hash with
        // no blob behind it, so a payload that forgot to store the bytes fails
        // here rather than producing a device whose state is gone.
        SQLite::Statement st(c.db,
            "INSERT INTO plugin_state(device_id, stream_role, state_hash, format_hint) "
            "VALUES (?,?,?,?) "
            "ON CONFLICT(device_id, stream_role) DO UPDATE SET "
            "state_hash = excluded.state_hash, format_hint = excluded.format_hint");
        st.bind(1, dev);
        st.bind(2, role);
        st.bind(3, p.at("hash").get<std::string>());
        st.bind(4, p.value("hint", std::string{}));
        st.exec();
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool deviceLoadStateInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto dev  = p.at("dev").get<std::int64_t>();
        const auto role = p.at("role").get<std::string>();

        inv = Payload::object();
        inv["dev"]  = dev;
        inv["role"] = role;
        // The runtime opener can differ from the last saved image, including
        // when that image has no row. Keep the canonical before-image below.
        if (const auto live = p.find("undoLiveHash"); live != p.end()) inv["liveHash"] = *live;

        SQLite::Statement st(c.db,
            "SELECT state_hash, format_hint FROM plugin_state "
            "WHERE device_id = ? AND stream_role = ?");
        st.bind(1, dev);
        st.bind(2, role);
        if (!st.executeStep()) { inv["hash"] = nullptr; return true; }
        inv["hash"] = st.getColumn(0).getString();
        inv["hint"] = st.getColumn(1).getString();
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// --- device.setPanel --------------------------------------------------------
//
// ADR-0154: the whole panel list at once. Adding, removing and reordering are
// all "the list is now this", which keeps the op symmetric and one gesture
// one op. Null returns the device to Live's default panel.

bool deviceSetPanelApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        if (!p.contains("params")) {
            err = "device.setPanel needs a 'params' key; use null for Live's default panel";
            return false;
        }
        const auto dev = p.at("dev").get<std::int64_t>();
        writePanel(c, dev, p.at("params"));
        if (p.contains("axes")) writeAxes(c, dev, p.at("axes"), p.at("params"), false);
        else if (const auto axes = captureAxes(c, dev); !axes.is_null())
            writeAxes(c, dev, axes, p.at("params"), true);
        // SC-652: ids remove mappings. Undo supplies their exact captured rows.
        if (p.contains("macroMappings")) {
            for (const auto& mapping : p.at("macroMappings")) {
                if (mapping.is_object() && mapping.at("target_device_id") == dev)
                    detail::restoreRow(c.db, "macro_mappings", mapping);
                else if (detail::eraseRowKey(c.db, "macro_mappings", {{"id", detail::signedInteger(mapping)},
                                                                      {"target_device_id", dev}}) != 1)
                    throw std::runtime_error("The macro mapping changed.");
            }
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool deviceSetPanelInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto dev = p.at("dev").get<std::int64_t>();
        inv = Payload::object();
        inv["dev"] = dev;
        inv["params"] = capturePanel(c, dev);
        if (const auto axes = captureAxes(c, dev); !axes.is_null() || p.contains("axes"))
            inv["axes"] = axes;
        if (p.contains("macroMappings")) {
            for (const auto& mapping : p.at("macroMappings"))
                inv["macroMappings"].push_back(mapping.is_object() ? mapping.at("id") :
                    detail::captureRow(c.db, "macro_mappings", "id", detail::signedInteger(mapping)).value());
        }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// --- device.setExpressionRoute --------------------------------------------
//
// ADR-0146, ADR-0149: the route a device plays with. A string sets it, null
// clears it back to Auto. Symmetric: the inverse is the row as it was.

bool deviceSetRouteApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        const auto dev = p.at("dev").get<std::int64_t>();
        if (!p.contains("route")) {
            err = "device.setExpressionRoute needs a 'route' key; use null for Auto";
            return false;
        }
        if (p.at("route").is_null()) {
            SQLite::Statement del(c.db, "DELETE FROM device_expression_routes WHERE device_id = ?");
            del.bind(1, dev);
            del.exec();
            return true;
        }
        SQLite::Statement st(c.db,
            "INSERT INTO device_expression_routes(device_id, route) VALUES (?,?) "
            "ON CONFLICT(device_id) DO UPDATE SET route = excluded.route");
        st.bind(1, dev);
        st.bind(2, p.at("route").get<std::string>());
        st.exec();
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool deviceSetRouteInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto dev = p.at("dev").get<std::int64_t>();
        inv = Payload::object();
        inv["dev"] = dev;
        SQLite::Statement st(c.db, "SELECT route FROM device_expression_routes WHERE device_id = ?");
        st.bind(1, dev);
        if (st.executeStep()) inv["route"] = st.getColumn(0).getString();
        else                  inv["route"] = nullptr;
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// --- device.setPreset -------------------------------------------------------
//
// Only the NAME. A preset change is a name and a pile of opaque bytes, and the
// bytes are `device.loadState`'s job in the same transaction -- separating
// them is what lets twenty preset auditions share one blob each rather than
// duplicating them through the undo log.

bool deviceSetPresetApply(OpContext& c, const Payload& p, std::string& err) {
    try {
        SQLite::Statement st(c.db, "UPDATE devices SET preset_name = ? WHERE id = ?");
        st.bind(1, p.at("preset").get<std::string>());
        st.bind(2, p.at("dev").get<std::int64_t>());
        if (st.exec() == 0) { err = "no such device"; return false; }
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

bool deviceSetPresetInverse(OpContext& c, const Payload& p, Payload& inv, std::string& err) {
    try {
        const auto dev = p.at("dev").get<std::int64_t>();
        SQLite::Statement st(c.db, "SELECT preset_name FROM devices WHERE id = ?");
        st.bind(1, dev);
        if (!st.executeStep()) { err = "no such device to capture"; return false; }
        inv = Payload::object();
        inv["dev"]    = dev;
        inv["preset"] = st.getColumn(0).getString();
        return true;
    } catch (const std::exception& e) { err = e.what(); return false; }
}

// ADR-0143: path-taking media APIs capture these replayable payloads.
constexpr Field kFFreeze[] = {
    {"id", FieldType::Int}, {"before", FieldType::Object}, {"after", FieldType::Object}};
constexpr Field kFMediaRow[] = {{"id", FieldType::Int}, {"row", FieldType::Object}};
constexpr Field kFMediaRelink[] = {{"id", FieldType::Int}, {"hash", FieldType::Text}, {"paths", FieldType::Object}};
constexpr Field kFControllerBind[] = {{"id", FieldType::Int}, {"binding", FieldType::Object, false}};
const OpDescriptor kHandWritten[] = {
    {"controller.bind", "Learn or replace a project controller binding", Scope::Edit, EngineImpact::None,
     kFControllerBind, false, false, controllerBindApply, controllerBindInverse, ""},
    {"controller.unbind", "Remove a project controller binding", Scope::Edit, EngineImpact::None, kFId, false,
     false, controllerUnbindApply, controllerUnbindInverse, "controller.bind"},
    {"media.import", "Import captured media metadata", Scope::Edit, EngineImpact::None, kFMediaRow, false,
     false, media::importApply, media::importInverse, "media.unlink"},
    {"media.unlink", "Unlink unreferenced media without deleting files", Scope::Edit, EngineImpact::None,
     kFId, false, false, media::unlinkApply, media::unlinkInverse, "media.import"},
    {"media.relink", "Relink the same media content", Scope::Edit, EngineImpact::Snapshot, kFMediaRelink,
     false, false, media::relinkApply, media::relinkInverse, ""},
    {"project.setScaleMode", "Change Scale Mode", Scope::Edit, EngineImpact::Snapshot,
     kFScaleMode, false, false, setScaleModeApply, setScaleModeInverse, ""},
    {"project.setTimeRulerFormat", "Change Time Ruler Format", Scope::Edit, EngineImpact::Snapshot,
     kFTimeRuler, false, false, setTimeRulerApply, setTimeRulerInverse, ""},
    {"project.setName", "Rename the project", Scope::Edit, EngineImpact::None, kFProjectName, false, false,
     setProjectNameApply, setProjectNameInverse, ""},

    // ADR-0174: native analog summing on a group. Turning it on or choosing a
    // flavour adds or replaces nodes; the drive is a gain on nodes that exist.
    {"group.setSumming", "Turn a group's analog summing on or off", Scope::Edit, EngineImpact::GraphRebuild,
     kFSummingEnabled, false, false, summingEnabledApply, summingEnabledInverse, ""},
    {"group.setSummingFlavor", "Choose a group's summing console", Scope::Edit, EngineImpact::GraphRebuild,
     kFSummingFlavor, false, false, summingFlavorApply, summingFlavorInverse, ""},
    {"group.setSummingDrive", "Set how hard a group's summing is driven", Scope::Edit, EngineImpact::Snapshot,
     kFSummingDrive, true, false, summingDriveApply, summingDriveInverse, ""},

    {"group.setFreezeScope", "Set captured whole-group freeze scope", Scope::Edit, EngineImpact::GraphRebuild,
     kFFreeze, false, false, freeze::groupApply, freeze::groupInverse, ""},
    {"track.setFreeze", "Set captured track freeze state", Scope::Edit, EngineImpact::GraphRebuild, kFFreeze,
     false, false, freeze::apply, freeze::inverse, ""},
    {"track.create", "Create a track", Scope::Edit, EngineImpact::GraphRebuild,
     kFTrackCreate, false, false, trackCreateApply, trackCreateInverse, "track.delete"},
    {"track.setRole", "Set an anchor role", Scope::Edit, EngineImpact::GraphRebuild,
     kFTrackRole, false, false, trackRoleApply, trackRoleInverse, ""},
    {"track.delete", "Delete a track", Scope::Edit, EngineImpact::GraphRebuild,
     kFId, false, false, trackDeleteApply, trackDeleteInverse, "track.create"},
    {"track.setParent", "Move a track into or out of a group", Scope::Edit,
     EngineImpact::GraphRebuild, kFSetParent, false, false,
     trackSetParentApply, trackSetParentInverse, ""},

    {"clip.create", "Create a clip", Scope::Edit, EngineImpact::Snapshot, kFClipCreate, false, false,
     clipCreateApply, clipCreateInverse, "clip.delete"},
    {"clip.delete", "Delete a clip", Scope::Edit, EngineImpact::Snapshot, kFId, false, false, clipDeleteApply,
     clipDeleteInverse, "clip.create"},
    {"clip.attachAudio", "Attach audio to a clip", Scope::Edit, EngineImpact::GraphRebuild, kFAudioAttach,
     false, false, audioAttachApply, clipCreateInverse, "clip.detachAudio"},
    {"clip.detachAudio", "Detach unedited audio", Scope::Edit, EngineImpact::GraphRebuild, kFId, false, false,
     audioDetachApply, audioDetachInverse, "clip.attachAudio"},
    {"clip.move", "Move a clip in time, and optionally to another track", Scope::Edit, EngineImpact::Snapshot,
     kFClipMove, false, false, clipMoveApply, clipPlacementInverse, ""},
    {"clip.resize", "Change a clip's start and length", Scope::Edit, EngineImpact::Snapshot, kFClipResize,
     false, false, clipResizeApply, clipResizeInverse, ""},

    {"note.insert", "Add a note to a clip", Scope::Edit, EngineImpact::Snapshot, kFNoteFull, false, false,
     notes::noteInsertApply, notes::noteInsertInverse, "note.delete"},
    {"note.delete", "Remove a note from a clip", Scope::Edit, EngineImpact::Snapshot, kFNoteRef, false, false,
     notes::noteDeleteApply, notes::noteDeleteInverse, "note.insert"},
    {"note.move", "Move a note in time or pitch", Scope::Edit, EngineImpact::Snapshot, kFNoteMove, false,
     false, notes::noteMoveApply, notes::noteMoveInverse, ""},
    {"note.resize", "Change a note's length", Scope::Edit, EngineImpact::Snapshot, kFNoteResize, false, false,
     notes::noteResizeApply, notes::noteResizeInverse, ""},
    {"note.setVelocity", "Set a note's velocity", Scope::Edit, EngineImpact::Snapshot, kFNoteVel, true, false,
     notes::noteVelocityApply, notes::noteVelocityInverse, ""},
    {"note.setMute", "Activate or deactivate a MIDI note", Scope::Edit, EngineImpact::Snapshot,
     kFNoteMute, false, false, note_flags::mute, note_flags::muteInverse, ""},

    {"project.insertTempoEvent", "Add a tempo change", Scope::Edit, EngineImpact::Snapshot, kFTempoIns, false,
     false, tempoInsertApply, tempoInsertInverse, "project.removeTempoEvent"},
    {"project.removeTempoEvent", "Remove a tempo change", Scope::Edit, EngineImpact::Snapshot, kFPos, false,
     false, tempoRemoveApply, tempoRemoveInverse, "project.insertTempoEvent"},
    {"project.insertTimeSignature", "Add a time signature change", Scope::Edit, EngineImpact::Snapshot,
     kFSigIns, false, false, sigInsertApply, sigInsertInverse, "project.removeTimeSignature"},
    {"project.removeTimeSignature", "Remove a time signature change", Scope::Edit, EngineImpact::Snapshot,
     kFPos, false, false, sigRemoveApply, sigRemoveInverse, "project.insertTimeSignature"},

    {"chain.setDrum", "Set drum note mapping", Scope::Edit, EngineImpact::GraphRebuild, kFDrumMapping, false, false,
     drumMappingApply, drumMappingInverse, {}},
    {"chain.setDrumSend", "Set drum send", Scope::Edit, EngineImpact::GraphRebuild, kFDrumSend, false, false,
     drumSendApply, drumSendInverse, {}},
    {"chain.setVolume", "Set rack chain volume", Scope::Edit, EngineImpact::Snapshot, kFChainVolume, false, false,
     chainMixApply<true>, chainMixInverse, "chain.restoreMix"},
    {"chain.setPan", "Set rack chain pan", Scope::Edit, EngineImpact::Snapshot, kFChainPan, false, false,
     chainMixApply<false>, chainMixInverse, "chain.restoreMix"},
    {"chain.restoreMix", "Restore rack chain mix", Scope::Edit, EngineImpact::Snapshot, kFChainMixRestore, false, false,
     chainMixRestore, chainMixInverse, {}},
    {"chain.create", "Create a device chain", Scope::Edit, EngineImpact::GraphRebuild, kFChainCreate, false,
     false, chainCreateApply, chainCreateInverse, "chain.delete"},
    {"chain.delete", "Delete a device chain", Scope::Edit, EngineImpact::GraphRebuild, kFId, false, false,
     chainDeleteApply, chainDeleteInverse, "chain.create"},
    {"chain.setColor", "Set or clear a rack chain colour", Scope::Edit, EngineImpact::None, kFPaletteColor, false,
     false, chainColorApply, chainColorInverse, ""},

    {"device.insert", "Add a device to a chain", Scope::Edit, EngineImpact::GraphRebuild, kFDeviceInsert,
     false, false, deviceInsertApply, deviceInsertInverse, "device.remove"},
    {"device.remove", "Remove a device from a chain", Scope::Edit, EngineImpact::GraphRebuild, kFId, false,
     false, deviceRemoveApply, deviceRemoveInverse, "device.insert"},
    {"device.move", "Move a device within or between chains", Scope::Edit, EngineImpact::GraphRebuild,
     kFDeviceMove, false, false, deviceMoveApply, deviceMoveInverse, ""},
    // Coalescable: one knob gesture is a stream of these and undo should step
    // over the gesture, not through it (OPS.md 9.7, SPEC 7.3).
    {"device.setParam", "Set a device parameter", Scope::Edit, EngineImpact::Snapshot, kFDeviceParam, true,
     false, deviceSetParamApply, deviceSetParamInverse, ""},
    {"device.loadState", "Load opaque device state", Scope::Edit, EngineImpact::Snapshot, kFDeviceState,
     false, false, deviceLoadStateApply, deviceLoadStateInverse, ""},
    // ADR-0146, ADR-0149. Snapshot: the route is read by the device, not the
    // graph's shape.
    // ADR-0154. No engine impact: the panel is what the UI shows.
    {"device.setPanel", "Choose the parameters a plug-in's panel shows", Scope::Edit, EngineImpact::None,
     kFDevicePanel, false, false, deviceSetPanelApply, deviceSetPanelInverse, ""},
    {"device.setMpeZone", "Choose the plug-in MPE output zone and member count", Scope::Edit,
     EngineImpact::Snapshot, kFDeviceMpe, false, false, setDeviceZone, inverseDeviceZone, ""},
    {"device.setExpressionRoute", "Choose how per-note expression reaches a device", Scope::Edit,
     EngineImpact::Snapshot, kFDeviceRoute, false, false, deviceSetRouteApply, deviceSetRouteInverse, ""},
    {"device.setPreset", "Set a device's preset name", Scope::Edit, EngineImpact::Snapshot, kFDevicePreset,
     false, false, deviceSetPresetApply, deviceSetPresetInverse, ""},

    {"routing.setMidiTrackOutput", "Send MIDI to another track", Scope::Edit, EngineImpact::GraphRebuild,
     kFMidiTrackOutput, false, false, setMidiTrackOutput, inverseMidiTrackOutput, ""},
    {"routing.connect", "Connect two points in the signal path", Scope::Edit, EngineImpact::GraphRebuild,
     kFRouting, false, false, routingConnectApply, routingConnectInverse, "routing.disconnect"},
    {"routing.disconnect", "Remove a connection", Scope::Edit, EngineImpact::GraphRebuild, kFId, false, false,
     routingDisconnectApply, routingDisconnectInverse, "routing.connect"},

    // ADR-0131. No engine impact: a remark is read by people and the agent,
    // never by the audio graph.
    {"info.setText", "Edit Info Text", Scope::Edit, EngineImpact::Snapshot, kFInfoText, false, false,
     infoSetApply, infoSetInverse, ""},
    {"remark.add", "Anchor a remark to a track, clip, device or parameter", Scope::Edit, EngineImpact::None,
     kFRemarkAdd, false, false, remarkAddApply, remarkAddInverse, "remark.remove"},
    {"remark.remove", "Remove a remark", Scope::Edit, EngineImpact::None, kFId, false, false,
     remarkRemoveApply, remarkRemoveInverse, "remark.add"},
    {"remark.edit", "Change a remark's text", Scope::Edit, EngineImpact::None, kFRemarkEdit, false, false,
     remarkEditApply, remarkEditInverse, ""},
    {"remark.resolve", "Mark a remark resolved, or reopen it", Scope::Edit, EngineImpact::None,
     kFRemarkResolve, false, false, remarkResolveApply, remarkResolveInverse, ""},

    {"marker.create","Create a locator or cycle marker",Scope::Edit,EngineImpact::Snapshot,kFMarkerCreate,false,false,marker::create,marker::createInverse,"marker.delete"},
    {"marker.delete","Delete a marker and its text",Scope::Edit,EngineImpact::Snapshot,kFMarkerId,false,false,marker::erase,marker::eraseInverse,"marker.create"},
    {"marker.move","Move a marker in its own time base",Scope::Edit,EngineImpact::Snapshot,kFMarkerMove,true,false,marker::move,marker::moveInverse,""},
    {"marker.rename","Rename a marker",Scope::Edit,EngineImpact::Snapshot,kFMarkerName,false,false,marker::rename,marker::renameInverse,""},
    {"marker.setColor","Set or clear a marker palette colour",Scope::Edit,EngineImpact::Snapshot,kFPaletteColor,false,false,marker::color,marker::rowInverse,""},
    {"marker.resize","Resize a cycle marker",Scope::Edit,EngineImpact::Snapshot,kFMarkerLength,false,false,marker::resize,marker::rowInverse,""},
    {"marker.setNote","Set a marker's note",Scope::Edit,EngineImpact::Snapshot,kFMarkerText,false,false,marker::note,marker::detailsInverse,""},
    {"marker.setPrompt","Set a marker's literal prompt",Scope::Edit,EngineImpact::Snapshot,kFMarkerText,false,false,marker::prompt,marker::detailsInverse,""},

    {"cue.setMode", "Use solo buttons as Cue", Scope::Transport, EngineImpact::GraphRebuild,
     kFTransportFlag,false,true,cueModeApply,nullptr,""},
    {"cue.setOutput", "Select Cue Out", Scope::Transport, EngineImpact::Snapshot,
     kFCueFirst,false,true,cueOutputApply,nullptr,""},
    {"cue.setVolume", "Set Cue Volume", Scope::Transport, EngineImpact::Snapshot,
     kFCueDb,false,true,cueVolumeApply,nullptr,""},
    {"cue.changeVolume", "Change Cue Volume with Undo", Scope::Transport, EngineImpact::Snapshot,
     kFCueDb,false,false,cueVolumeApply,cueVolumeInverse,""},
    {"cue.setTrack", "Cue a track without changing its solo", Scope::Transport, EngineImpact::GraphRebuild,
     kFCueTrack,false,true,cueTrackApply,nullptr,""},
    {"cue.setReference", "Select and audition the exclusive reference", Scope::Transport, EngineImpact::GraphRebuild,
     kFCueReference,false,true,cueReferenceApply,nullptr,""},
    {"mixer.setMainOutput", "Select Main Out", Scope::Transport, EngineImpact::Snapshot,
     kFCueFirst,false,true,mainOutputApply,nullptr,""},
    {"mixer.setSoloInPlace", "Keep a soloed track's returns audible", Scope::Transport, EngineImpact::GraphRebuild,
     kFTransportFlag,false,true,soloInPlaceApply,nullptr,""},

    {"clip.setStartMarker","Set the clip source Start marker",Scope::Edit,EngineImpact::Snapshot,kFClipMarker,false,false,clip_properties::start,clip_properties::inverseStart,""},
    {"clip.setEndMarker","Set the clip source End marker",Scope::Edit,EngineImpact::Snapshot,kFClipMarker,false,false,clip_properties::end,clip_properties::inverse,""},
    {"clip.setLoop","Set the clip loop switch and window",Scope::Edit,EngineImpact::Snapshot,kFClipLoop,false,false,clip_properties::loop,clip_properties::inverse,""},
    {"clip.setTimeSignature","Set or inherit the clip signature",Scope::Edit,EngineImpact::Snapshot,kFClipSignature,false,false,clip_properties::signature,clip_properties::inverse,""},
    {"clip.setProgram","Set MIDI clip bank, sub-bank and program",Scope::Edit,EngineImpact::Snapshot,kFClipProgram,false,false,clip_properties::program,clip_properties::inverseProgram,""},
    {"clip.setScale","Set or inherit the clip scale",Scope::Edit,EngineImpact::Snapshot,kFClipScale,false,false,clip_properties::scale,clip_properties::inverseScale,""},

    {"arranger.setLoopRange", "Set Arrangement loop and punch positions", Scope::Edit, EngineImpact::Snapshot,
     kFTransportLoopRange, false, false, transportLoopRange, transportLoopRangeInverse, ""},

    // Ephemeral: performance, not editing. No inverse, and undo skips them.
    {"transport.play", "Start playback", Scope::Transport, EngineImpact::None,
     {}, false, true, transportNoop, nullptr, ""},
    {"transport.stop", "Stop playback", Scope::Transport, EngineImpact::None,
     {}, false, true, transportNoop, nullptr, ""},
    {"transport.seek", "Move the playhead", Scope::Transport, EngineImpact::None,
     kFTransportSeek, false, true, transportNoop, nullptr, ""},
    {"transport.setLoop", "Set the loop region", Scope::Transport, EngineImpact::Snapshot,
     kFTransportLoop, false, true, transportLoop, nullptr, ""},
    {"transport.setLoopEnabled", "Switch the Arrangement loop on or off", Scope::Transport, EngineImpact::Snapshot,
     kFTransportFlag, false, true, transportLoopEnabled, nullptr, ""},
    {"transport.setCountIn", "Set the recording count-in", Scope::Transport, EngineImpact::Snapshot,
     kFTransportCountIn, false, true, transportCountIn, nullptr, ""},
    {"transport.setLaunchQuantization", "Set Global Quantization", Scope::Transport, EngineImpact::Snapshot,
     kFTransportQuantization, false, true, transportLaunchQuantization, nullptr, ""},
    {"session.setFollowActionsEnabled", "Enable Session Follow Actions", Scope::Session, EngineImpact::Snapshot,
     kFTransportFlag, false, true, sessionFollowActions, nullptr, ""},
    {"transport.setPunch", "Set the recording punch points", Scope::Transport, EngineImpact::Snapshot,
     kFTransportPunch, false, true, transportPunch, nullptr, ""},
    {"transport.setSongStart", "Set or clear the song start", Scope::Transport, EngineImpact::Snapshot,
     kFTransportSongStart, false, true, transportSongStart, nullptr, ""},
    {"transport.editSongStart", "Set or clear the song start with Undo", Scope::Edit, EngineImpact::Snapshot,
     kFTransportEditSongStart, false, false, transportEditSongStart, songStartInverse, ""},
    {"transport.setRecord", "Arm or disarm the transport", Scope::Transport,
     EngineImpact::GraphRebuild, kFTransportFlag, false, true,
     transportNoop, nullptr, ""},
    {"transport.setMetronome", "Toggle the metronome", Scope::Transport,
     EngineImpact::Snapshot, kFTransportFlag, false, true,
     transportMetronome, nullptr, ""},
    {"transport.setMetronomeOptions", "Set how the metronome clicks", Scope::Transport, EngineImpact::Snapshot,
     kFMetronomeOptions, false, true, transportMetronomeOptions, nullptr, ""},
    {"transport.setMetronomeLevel", "Change the metronome level with Undo", Scope::Transport, EngineImpact::Snapshot,
     kFMetronomeLevel, false, false, transportMetronomeOptions, metronomeLevelInverse, ""},
};

}  // namespace

bool detail::captureDeviceForCopy(OpContext& c, std::int64_t id, Payload& settings, std::string& error) {
    return captureDeviceSettings(c, {{"id", id}}, settings, error, false);
}

std::span<const OpDescriptor> builtinOps() {
    static const std::vector<OpDescriptor> all = [] {
        std::vector<OpDescriptor> v(std::begin(kHandWritten), std::end(kHandWritten));
        const auto noteOps = notes::transformOps();
        v.insert(v.end(), noteOps.begin(), noteOps.end());
        const auto noteDiffOps = notes::diffOps();
        v.insert(v.end(), noteDiffOps.begin(), noteDiffOps.end());
        const auto controllerOps = controllers::laneOps();
        v.insert(v.end(), controllerOps.begin(), controllerOps.end());
        const auto captureOps = capture::midiOps();
        v.insert(v.end(), captureOps.begin(), captureOps.end());
        appendScalars(v, std::make_index_sequence<kScalarCount>{});
        const auto split=splitPanOps();v.insert(v.end(),split.begin(),split.end());
        const auto editing=clipEditOps();v.insert(v.end(),editing.begin(),editing.end());
        const auto fadeSettings=autoFadeOps();v.insert(v.end(),fadeSettings.begin(),fadeSettings.end());
        v.push_back(clip_volume::operation());
        const auto pitchEdits=pitchEditStoreOps();v.insert(v.end(),pitchEdits.begin(),pitchEdits.end());
        const auto takeLanes=takeLaneOps();v.insert(v.end(),takeLanes.begin(),takeLanes.end());
        const auto builtins=builtinReferenceOps();v.insert(v.end(),builtins.begin(),builtins.end());
        const auto recording=trackRecordingOps();
        v.insert(v.end(),recording.begin(),recording.end());
        const auto trackInputs=trackAudioInputOps();
        v.insert(v.end(),trackInputs.begin(),trackInputs.end());
        const auto trackOutputs=trackAudioOutputOps();
        v.insert(v.end(),trackOutputs.begin(),trackOutputs.end());
        const auto taps=returnSendTapOps();v.insert(v.end(),taps.begin(),taps.end());
        const auto keys=deviceKeyRouteOps();v.insert(v.end(),keys.begin(),keys.end());
        const auto launch = engine::launchOperationDescriptors();
        v.insert(v.end(), launch.begin(), launch.end());
        const auto session = sessionEditOps();
        v.insert(v.end(), session.begin(), session.end());
        const auto performance = sessionPerformanceOps();
        v.insert(v.end(), performance.begin(), performance.end());
        const auto automation = automation::descriptors();
        v.insert(v.end(), automation.begin(), automation.end());
        const auto lanes = automation::laneDescriptors();
        v.insert(v.end(), lanes.begin(), lanes.end());
        const auto tuningOps=tunings::ops();
        v.insert(v.end(),tuningOps.begin(),tuningOps.end());
        const auto roots=historyRootOps();v.insert(v.end(),roots.begin(),roots.end());
        return v;
    }();
    return all;
}

}  // namespace adi
