// SPDX-License-Identifier: GPL-3.0-or-later

#include "adi/store_rows.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/clip_fade_shapes.hpp"
#include "adi/ops.hpp"
#include "adi/controller_lanes.hpp"

#include "adi/blob.hpp"
#include "adi/pitch_edit_store.hpp"
#include "adi/store.hpp"
#include "adi/track_audio_input.hpp"
#include "adi/engine/plan.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <cstring>
#include <set>

adi::NoteVariations adi::readNoteVariations(const SQLite::Database& db, std::int64_t clip) {
    NoteVariations values;
    if (!db.tableExists("note_variations")) return values;
    SQLite::Statement st(db, "SELECT note_id,group_id,deviation,mode FROM note_variations WHERE clip_id=?");
    st.bind(1, clip);
    while (st.executeStep()) {
        const auto id = std::bit_cast<std::uint64_t>(st.getColumn(0).getInt64());
        values[id] = {st.getColumn(1).getInt64(), st.getColumn(2).getInt(), !st.isColumnNull(3) && st.getColumn(3).getString() == "one"};
    }
    return values;
}

std::map<std::int64_t,adi::ClipWarpSettings> adi::readClipWarpSettings(
    const SQLite::Database& db,std::optional<std::int64_t> clip) {
    std::map<std::int64_t,ClipWarpSettings> result;
    if (!db.tableExists("clip_warp_settings")) return result;
    const std::string sql="SELECT clip_id,preserve,loop_mode,transient_envelope,tones_grain,texture_grain,"
                          "fluctuation,formants,envelope,seed FROM clip_warp_settings";
    SQLite::Statement st(db,clip ? sql+" WHERE clip_id=?" : sql);
    if (clip) st.bind(1,*clip);
    while (st.executeStep()) {
        auto& value=result[st.getColumn(0).getInt64()];
        if (!st.isColumnNull(1)) value.preserve=st.getColumn(1).getInt();
        if (!st.isColumnNull(2)) value.loopMode=st.getColumn(2).getInt();
        if (!st.isColumnNull(3)) value.transientEnvelope=st.getColumn(3).getInt();
        if (!st.isColumnNull(4)) value.tonesGrain=st.getColumn(4).getDouble();
        if (!st.isColumnNull(5)) value.textureGrain=st.getColumn(5).getDouble();
        if (!st.isColumnNull(6)) value.fluctuation=st.getColumn(6).getDouble();
        if (!st.isColumnNull(7)) value.formants=st.getColumn(7).getDouble();
        if (!st.isColumnNull(8)) value.envelope=st.getColumn(8).getInt();
        if (!st.isColumnNull(9)) value.seed=static_cast<std::uint64_t>(st.getColumn(9).getInt64());
    }
    return result;
}

namespace adi::rows {
namespace {

// --- column helpers ---------------------------------------------------------
//
// Every one of these exists because the alternative is `st.getColumn(4).isNull()
// ? std::nullopt : std::optional(st.getColumn(4).getInt64())`, written eighty
// times, where getting the index wrong in the second half of the expression is
// invisible. Naming the column once per read is the point.

std::optional<std::int64_t> optInt(const SQLite::Statement& st, int i) {
    if (st.getColumn(i).isNull()) return std::nullopt;
    return st.getColumn(i).getInt64();
}

std::optional<std::string> optText(const SQLite::Statement& st, int i) {
    if (st.getColumn(i).isNull()) return std::nullopt;
    return st.getColumn(i).getString();
}

bool flag(const SQLite::Statement& st, int i) { return st.getColumn(i).getInt() != 0; }

/// Run one query, feeding each row to `onRow`. Returns false and names the
/// table in `m.problems` if anything threw.
///
/// The catch is the whole reason this is a function. Every table is read the
/// same way and every table can fail the same way -- a newer schema that
/// renamed a column, a file opened read-only mid-checkpoint -- and a projection
/// that throws out of the middle leaves the caller holding a half-built Model
/// with no way to tell which half.
template <typename Fn>
bool query(Model& m, const SQLite::Database& db, const char* table, const char* sql,
           Fn onRow) {
    try {
        SQLite::Statement st(const_cast<SQLite::Database&>(db), sql);
        while (st.executeStep()) onRow(st);
        return true;
    } catch (const std::exception& e) {
        m.problems.push_back(std::string(table) + ": " + e.what());
        return false;
    }
}

template <typename Fn>
void guarded(std::vector<std::string>& problems, const char* table, Fn fn) {
    try {
        fn();
    } catch (const std::exception& e) {
        problems.push_back(std::string(table) + ": " + e.what());
    }
}

template <typename Fn>
void guarded(Model& m, const char* table, Fn fn) {
    guarded(m.problems, table, std::move(fn));
}

}  // namespace

bool clipRamAvailable(const Store& store) {
    return store.db().tableExists("clip_ram");
}

bool midiMpeRoutingAvailable(const Store& store) {
    SQLite::Statement version(store.db(), "PRAGMA user_version");
    return version.executeStep() && version.getColumn(0).getInt() >= kMidiMpeSchemaUserVersion;
}

std::optional<MidiOutput> decodeMidiOutput(std::span<const std::byte> data, bool allowMpe) {
    std::string error;
    const auto mapping = decodeFromLog(data, error);
    if (!mapping || !mapping->is_object() || !mapping->contains("midiPort") ||
        !mapping->at("midiPort").is_string() || !mapping->contains("midiChannel") ||
        !mapping->at("midiChannel").is_number_integer()) return {};
    auto port = mapping->at("midiPort").get<std::string>();
    const auto channel = mapping->at("midiChannel").get<std::int64_t>();
    if (!port.starts_with("out:") || port.size() <= 4 || channel < 1 || channel > 16) return {};
    MidiOutput result{std::move(port), static_cast<int>(channel)};
    if (allowMpe && (mapping->contains("mpeZone") || mapping->contains("mpeMembers"))) {
        const auto zone = mapping->find("mpeZone");
        const auto count = mapping->find("mpeMembers");
        if (zone == mapping->end() || count == mapping->end() ||
            !zone->is_string() || !count->is_number_integer()) return {};
        const auto& name = zone->get_ref<const std::string&>();
        const auto members = count->get<std::int64_t>();
        if ((name != "lower" && name != "upper") || members < 1 || members > 15) return {};
        result.mpeZone = engine::MpeOutputZone{name == "upper", static_cast<std::uint8_t>(members)};
    }
    return result;
}

// --- notes ------------------------------------------------------------------

/// Decode one clip's `ANOT` blob into notes.
///
/// `at()` rather than `all()`: a clip's note count comes from the file, and
/// `all()` refuses above 8.4M records rather than allocating on a corrupt
/// header's word. Striding by the header's `rec_size` is what makes a v2 record
/// readable by this v1 build (ADR-0023) -- never `sizeof(NoteRecord)`.
namespace {
void readClipNotesInto(const Store& store, std::int64_t clipId, std::vector<Note>& notes,
                       std::vector<std::string>& problems) {
    const auto blob = store.getEventStream(clipId, "notes");
    if (!blob) return;
    NoteVariations variations;
    guarded(problems, "note_variations", [&] { variations = readNoteVariations(store.db(), clipId); });

    const StreamReader<NoteRecord> r(*blob, FourCC::Notes);
    if (!r.ok()) {
        problems.push_back("clips#" + std::to_string(clipId) +
                           ": note stream is not readable (" +
                           std::string(toString(r.error())) + ")");
        return;
    }

    for (std::uint32_t i = 0; i < r.count(); ++i) {
        const auto rec = r.at(i);
        if (!rec) break;
        Note n;
        n.clipId = clipId;
        n.startTicks = rec->start_ticks;
        n.durTicks = rec->dur_ticks;
        n.key = rec->key;
        n.velOn = rec->vel_on;
        n.velOff = rec->vel_off;
        n.channel = rec->channel;
        n.probability = rec->probability;
        n.tuningCents = static_cast<double>(rec->tuning_cents);
        n.flags = rec->flags;
        n.noteId = rec->note_id;
        if (const auto it = variations.find(n.noteId); it != variations.end()) n.variation = it->second;
        notes.push_back(n);
    }
}
} // namespace

void readClipNotes(Model& m, const Store& store, std::int64_t clipId) {
    readClipNotesInto(store, clipId, m.notes, m.problems);
}

static PitchExtractionRows readPitchExtractionRows(const SQLite::Database& db) {
    PitchExtractionRows result;
    try {
        if (!db.tableExists("clip_pitch_extractions")) return result;
        SQLite::Statement query(db, "SELECT clip_id FROM clip_pitch_extractions ORDER BY clip_id");
        while (query.executeStep()) result.clipIds.push_back(query.getColumn(0).getInt64());
        return result;
    } catch (const std::exception&) {
        return {{}, true};
    }
}

std::map<std::int64_t, MidiTrackOutput> readMidiTrackOutputs(const Store& store) {
    std::map<std::int64_t, MidiTrackOutput> outputs;
    if (!store.db().tableExists("midi_track_outputs")) return outputs;
    SQLite::Statement routes(store.db(),
        "SELECT o.track_id,o.destination_track_id,o.channel FROM midi_track_outputs o "
        "JOIN tracks a ON a.id=o.track_id JOIN tracks b ON b.id=o.destination_track_id "
        "WHERE a.kind IN ('midi','instrument') AND b.kind IN ('midi','instrument') "
        "AND a.id<>b.id AND o.channel BETWEEN 1 AND 16");
    while (routes.executeStep())
        outputs.emplace(routes.getColumn(0).getInt64(),
                        MidiTrackOutput{routes.getColumn(1).getInt64(), routes.getColumn(2).getInt()});
    return outputs;
}

std::map<std::int64_t, CustomControllerLayout> readCustomControllerLayouts(const Store& store) {
    std::map<std::int64_t, CustomControllerLayout> result;
    if (!store.db().tableExists("track_custom_controller_layouts")) return result;
    SQLite::Statement rows(store.db(), "SELECT track_id,pinned_key,play_octave,pitch_class,map_to,skip_every,"
                                      "octave_every,unfilled FROM track_custom_controller_layouts");
    while (rows.executeStep()) {
        const auto subset = controllerLayout(rows.getColumn(4).getString());
        const auto policy = rows.getColumn(7).getString();
        if (!subset || *subset == ControllerLayout::Closest || (policy != "following" && policy != "silence"))
            throw std::runtime_error("invalid custom MIDI layout");
        result.emplace(rows.getColumn(0).getInt64(),
                       CustomControllerLayout{rows.getColumn(1).getInt64(), rows.getColumn(2).getInt64(),
                                              rows.getColumn(3).getInt64(), *subset, rows.getColumn(5).getInt64(),
                                              rows.getColumn(6).getInt64(), policy == "following"});
    }
    return result;
}

std::map<std::int64_t, ControllerLayout> readControllerLayouts(const Store& store) {
    std::map<std::int64_t, ControllerLayout> result;
    if (!store.db().tableExists("track_controller_layouts")) return result;
    SQLite::Statement layouts(store.db(), "SELECT track_id,layout FROM track_controller_layouts");
    while (layouts.executeStep()) {
        const auto layout = controllerLayout(layouts.getColumn(1).getString());
        if (!layout) throw std::runtime_error("unknown MIDI controller layout");
        result.emplace(layouts.getColumn(0).getInt64(), *layout);
    }
    return result;
}

static Model readModel(const Store& store, clip_edit::ProjectPitchEditsRead* pitchEdits,
                       PitchExtractionRows* extractions) {
    Model m;
    const SQLite::Database& db = store.db();

    // One read transaction around the whole read. Without it a writer on
    // another connection can commit between two of these queries and the
    // projection describes a project that never existed -- tracks from before
    // an edit, clips from after. SQLite gives us this for free in WAL mode; it
    // is not free if nobody asks for it.
    std::optional<SQLite::Transaction> txn;
    try {
        // An offline renderer may already hold a read snapshot while it loads
        // rows, device chunks and filename metadata. Keep that outer snapshot;
        // neither nest BEGIN nor commit a transaction owned by the caller.
        if (sqlite3_get_autocommit(db.getHandle()) != 0)
            txn.emplace(const_cast<SQLite::Database&>(db), SQLite::TransactionBehavior::DEFERRED);
    } catch (const std::exception& e) {
        m.problems.push_back(std::string("read transaction: ") + e.what());
    }

    std::map<std::int64_t, ReturnSendTap> returnTaps;
    guarded(m, "return_send_taps", [&] { returnTaps = readReturnSendTaps(store); });
    std::map<std::int64_t, IndividualSendTap> individualTaps;
    guarded(m, "routing_send_taps", [&] { individualTaps = readIndividualSendTaps(db); });

    query(m, db, "project",
          "SELECT name, sample_rate, ppq, length_ticks, author, notes "
          "FROM project WHERE id = 1",
          [&](const SQLite::Statement& st) {
              m.project.name = st.getColumn(0).getString();
              m.project.sampleRate = st.getColumn(1).getInt64();
              m.project.ppq = st.getColumn(2).getInt64();
              m.project.lengthTicks = st.getColumn(3).getInt64();
              m.project.author = st.getColumn(4).getString();
              m.project.notes = st.getColumn(5).getString();
          });

    std::int64_t lastTempoTick = -1;
    query(m, db, "tempo_map",
          "SELECT pos_ticks, bpm, curve, tension FROM tempo_map ORDER BY pos_ticks, id",
          [&](const SQLite::Statement& st) {
              TempoEvent e;
              e.posTicks = st.getColumn(0).getInt64();
              e.bpm = st.getColumn(1).getDouble();
              e.curve = st.getColumn(2).getInt64();
              e.tension = st.getColumn(3).getDouble();
              if (e.posTicks < 0 || e.posTicks <= lastTempoTick ||
                  !std::isfinite(e.bpm) || e.bpm <= 0.0 || e.bpm >= 1000.0 ||
                  e.curve < 0 || e.curve > 2 || !std::isfinite(e.tension)) {
                  m.problems.push_back("tempo_map: invalid tempo row ignored");
                  return;
              }
              lastTempoTick = e.posTicks;
              m.tempo.push_back(e);
          });

    std::int64_t lastSigTick = -1;
    query(m, db, "time_signature_map",
          "SELECT pos_ticks, numerator, denominator FROM time_signature_map "
          "ORDER BY pos_ticks, id",
          [&](const SQLite::Statement& st) {
              TimeSignature s;
              s.posTicks = st.getColumn(0).getInt64();
              s.numerator = st.getColumn(1).getInt64();
              s.denominator = st.getColumn(2).getInt64();
              const bool validDen = s.denominator == 1 || s.denominator == 2 || s.denominator == 4 ||
                                    s.denominator == 8 || s.denominator == 16 || s.denominator == 32 ||
                                    s.denominator == 64 || s.denominator == 128;
              if (s.posTicks < 0 || s.posTicks <= lastSigTick ||
                  s.numerator < 1 || s.numerator > 255 || !validDen) {
                  m.problems.push_back("time_signature_map: invalid time signature row ignored");
                  return;
              }
              lastSigTick = s.posTicks;
              m.signatures.push_back(s);
          });

    query(m,db,"tuning_systems","SELECT id,name,source,period_cents,description FROM tuning_systems",
          [&](const SQLite::Statement& row){TuningSystem value;value.id=row.getColumn(0).getInt64();value.name=row.getColumn(1).getString();
              value.source=row.getColumn(2).getString();value.periodCents=row.getColumn(3).getDouble();value.description=row.getColumn(4).getString();m.tunings.push_back(std::move(value));});
    query(m,db,"tuning_degrees","SELECT tuning_id,degree,cents,name FROM tuning_degrees ORDER BY tuning_id,degree",
          [&](const SQLite::Statement& row){m.tuningDegrees.push_back({row.getColumn(0).getInt64(),row.getColumn(1).getInt64(),row.getColumn(2).getDouble(),row.getColumn(3).getString()});});
    query(m,db,"key_map","SELECT id,pos_ticks,root,scale_id,scale_mask FROM key_map ORDER BY pos_ticks",
          [&](const SQLite::Statement& row){KeyEvent value;value.id=row.getColumn(0).getInt64();value.posTicks=row.getColumn(1).getInt64();value.root=row.getColumn(2).getInt64();
              value.scaleId=row.getColumn(3).getString();value.mask=row.getColumn(4).getInt64();m.keyEvents.push_back(std::move(value));});
    query(m,db,"key_map_tunings","SELECT key_map_id,tuning_id FROM key_map_tunings",
          [&](const SQLite::Statement& row){m.keyTunings.push_back({row.getColumn(0).getInt64(),row.getColumn(1).getInt64()});});
    query(m,db,"key_map_degrees","SELECT key_map_id,degree FROM key_map_degrees ORDER BY key_map_id,degree",
          [&](const SQLite::Statement& row){m.keyDegrees.push_back({row.getColumn(0).getInt64(),row.getColumn(1).getInt64()});});

    query(m, db, "tracks",
          "SELECT id, parent_id, index_in_parent, kind, name, color, time_base, "
          "       frozen, locked, muted, soloed, solo_defeat, record_armed, "
          "       monitor_mode, input_ref, automation_mode, freeze_media_id "
          "FROM tracks",
          [&](const SQLite::Statement& st) {
              Track t;
              t.id = st.getColumn(0).getInt64();
              t.parentId = optInt(st, 1);
              t.indexInParent = st.getColumn(2).getInt64();
              t.kind = st.getColumn(3).getString();
              t.name = st.getColumn(4).getString();
              t.color = optInt(st, 5);
              t.timeBase = st.getColumn(6).getInt64();
              t.frozen = flag(st, 7);
              t.locked = flag(st, 8);
              t.muted = flag(st, 9);
              t.soloed = flag(st, 10);
              t.soloDefeat = flag(st, 11);
              t.recordArmed = flag(st, 12);
              t.monitorMode = st.getColumn(13).getInt64();
              t.inputRef = optText(st, 14);
              t.automationMode = st.getColumn(15).getInt64();
              t.freezeMediaId = optInt(st, 16);
              if(const auto tap=returnTaps.find(t.id);tap!=returnTaps.end())t.returnSendTap=tap->second;
              m.tracks.push_back(std::move(t));
          });

    std::map<std::int64_t,Track*> trackById;
    for(auto& track:m.tracks)trackById.emplace(track.id,&track);
    bool hasTrackInputs = false;
    guarded(m, "track_inputs", [&] { hasTrackInputs = hasTrackAudioInputStorage(store); });
    if (hasTrackInputs)
        query(m, db, "track_inputs", "SELECT * FROM track_inputs ORDER BY track_id",
              [&](const SQLite::Statement& st) {
                  const auto destination = st.getColumn(0).getInt64();
                  const auto source = st.getColumn(1).getInt64();
                  const auto receiver = trackById.find(destination);
                  const auto sender = trackById.find(source);
                  const auto tap = trackAudioTapFromKey(st.getColumn(2).getString());
                  if (receiver == trackById.end() || receiver->second->kind != "audio" ||
                      sender == trackById.end() || !supportsTrackAudioInputSource(sender->second->kind) ||
                      source <= 0 || destination <= 0 || source == destination || !tap) {
                      m.problems.push_back("track_inputs#" + std::to_string(destination) + ": invalid audio input");
                      return;
                  }
                  TrackAudioInput input{source, *tap};
                  if (*tap == engine::Tap::PluginOutput) {
                      input.sourceDevice = st.getColumn("source_device_id").getInt64();
                      input.outputIndex = static_cast<std::uint32_t>(st.getColumn("output_index").getInt64());
                  }
                  receiver->second->audioInput = input;
              });
    bool hasTrackOutputs = false;
    guarded(m, "track_outputs", [&] { hasTrackOutputs = db.tableExists("track_outputs"); });
    if (hasTrackOutputs)
        query(m, db, "track_outputs", "SELECT track_id,mode,output_ref FROM track_outputs ORDER BY track_id",
              [&](const SQLite::Statement& st) {
                  const auto id = st.getColumn(0).getInt64();
                  const auto track = trackById.find(id);
                  const auto mode = st.getColumn(1).getString();
                  const auto ref = st.getColumn(2).getString();
                  if (track == trackById.end() || (!(mode == "sends_only" && st.isColumnNull(2)) &&
                      !(mode == "ext_out" && validOutputRef(ref)))) {
                      m.problems.push_back("track_outputs#" + std::to_string(id) + ": invalid track or output mode");
                      return;
                  }
                  track->second->audioOutputMode = mode == kTrackAudioOutputModeKeys[1]
                      ? TrackAudioOutputMode::SendsOnly : TrackAudioOutputMode::ExtOut;
                  track->second->outputRef = ref;
              });
    guarded(m, "midi_track_outputs", [&] {
        for (const auto& [id, output] : readMidiTrackOutputs(store))
            if (const auto track = trackById.find(id); track != trackById.end())
                track->second->midiTrackOutput = output;
    });
    guarded(m, "track_controller_layouts", [&] {
        for (const auto& [id, layout] : readControllerLayouts(store))
            if (const auto track = trackById.find(id); track != trackById.end())
                track->second->layout = layout;
    });
    std::string recordingSql;
    guarded(m, "track_recording_options", [&] { recordingSql = trackRecordingOptionsQuery(store); });
    if (!recordingSql.empty())
        query(m,db,"track_recording_options",recordingSql.c_str(),
        [&](const SQLite::Statement& statement) {
            const auto found=trackById.find(statement.getColumn(0).getInt64());if(found==trackById.end())return;
            auto& options=found->second->recording;
            options.recordEnabled=flag(statement,1);options.recordGrid=statement.getColumn(2).getString();
            options.playEnabled=flag(statement,3);options.playGrid=statement.getColumn(4).getString();
            options.playForgivenessMs=statement.getColumn(5).getDouble();options.keepMonitoringLatency=flag(statement,6);
            if(!statement.getColumn(7).isNull())options.recordTriplets=statement.getColumn(7).getString();
        });

    query(m, db, "mixer_strip",
          "SELECT track_id, volume_db, pan, pan_law, width, input_gain_db, "
          "       phase_invert, delay_samples, vca_group_id FROM mixer_strip",
          [&](const SQLite::Statement& st) {
              MixerStrip s;
              s.trackId = st.getColumn(0).getInt64();
              s.volumeDb = st.getColumn(1).getDouble();
              s.pan = st.getColumn(2).getDouble();
              s.panLaw = st.getColumn(3).getInt64();
              s.width = st.getColumn(4).getDouble();
              s.inputGainDb = st.getColumn(5).getDouble();
              s.phaseInvert = flag(st, 6);
              s.delaySamples = st.getColumn(7).getInt64();
              s.vcaGroupId = optInt(st, 8);
              m.strips.push_back(s);
          });

    std::map<std::int64_t,MixerStrip*> panStripOf;
    for(auto& strip:m.strips)panStripOf[strip.trackId]=&strip;
    query(m, db, "mixer_pan_settings",
          "SELECT track_id, mode, pan_left, pan_right FROM mixer_pan_settings ORDER BY track_id",
          [&](const SQLite::Statement& st) {
              const auto id=st.getColumn(0).getInt64();
              if(const auto it=panStripOf.find(id);it!=panStripOf.end()) {
                  it->second->panMode=st.getColumn(1).getString();
                  it->second->panLeft=st.getColumn(2).getDouble();
                  it->second->panRight=st.getColumn(3).getDouble();
              }
          });

    query(m, db, "lanes",
          "SELECT id, track_id, ord, name, kind, muted, is_comp_target FROM lanes",
          [&](const SQLite::Statement& st) {
              Lane l;
              l.id = st.getColumn(0).getInt64();
              l.trackId = st.getColumn(1).getInt64();
              l.ord = st.getColumn(2).getInt64();
              l.name = st.getColumn(3).getString();
              l.kind = st.getColumn(4).getString();
              l.muted = flag(st, 5);
              l.isCompTarget = flag(st, 6);
              m.lanes.push_back(std::move(l));
          });

    std::set<std::int64_t> slotted;
    bool hasClipSlots = false;
    guarded(m, "clip_slots", [&] { hasClipSlots = db.tableExists("clip_slots"); });
    if (hasClipSlots &&
        !query(m, db, "clip_slots", "SELECT clip_id FROM main.clip_slots WHERE clip_id IS NOT NULL",
            [&](const SQLite::Statement& st) { slotted.insert(st.getColumn(0).getInt64()); }))
        return m; // A malformed ownership table cannot place unknown clips on the timeline.

    query(m, db, "clips",
          "SELECT id,track_id,lane_id,kind,name,color,time_base,pos_ticks,"
          "pos_ns,length_ticks,length_ns,loop_enabled,loop_start_ticks,loop_len_ticks,"
          "content_offset_ticks,muted,gain_db,fade_in_ticks,fade_out_ticks,fade_in_curve,"
          "fade_out_curve,alias_of FROM clips",
          [&](const SQLite::Statement& st) {
              Clip c;
              c.id = st.getColumn(0).getInt64();
              c.trackId = st.getColumn(1).getInt64();
              c.laneId = optInt(st, 2);
              c.kind = st.getColumn(3).getString();
              c.name = st.getColumn(4).getString();
              c.color = optInt(st, 5);
              c.timeBase = st.getColumn(6).getInt64();
              c.posTicks = optInt(st, 7);
              c.posNs = optInt(st, 8);
              c.lengthTicks = optInt(st, 9);
              c.lengthNs = optInt(st, 10);
              c.loopEnabled = flag(st, 11);
              c.loopStartTicks = st.getColumn(12).getInt64();
              c.loopLenTicks = optInt(st, 13);
              c.contentOffsetTicks = st.getColumn(14).getInt64();
              c.muted = flag(st, 15);
              c.gainDb = st.getColumn(16).getDouble();
              c.fadeInTicks = st.getColumn(17).getInt64();
              c.fadeOutTicks = st.getColumn(18).getInt64();
              c.fadeInCurve = st.getColumn(19).getInt64();
              c.fadeOutCurve = st.getColumn(20).getInt64();
              c.aliasOf = optInt(st, 21);
              auto& list = slotted.contains(c.id) ? m.slotClips : m.clips;
              list.push_back(std::move(c));
          });

    std::map<std::int64_t,Clip*> fadeClipOf;
    for(auto& clip:m.clips)fadeClipOf[clip.id]=&clip;
    for(auto& clip:m.slotClips)fadeClipOf[clip.id]=&clip;
    // Read clip_properties independently after probing its columns so an absent
    // or partial 2.x/N33 table never drops clips from the song.
    std::set<std::string> clipPropColumns;
    guarded(m, "clip_properties", [&] {
        SQLite::Statement info(db, "PRAGMA table_info(clip_properties)");
        while (info.executeStep()) clipPropColumns.insert(info.getColumn(1).getString());
    });
    if (clipPropColumns.contains("clip_id")) {
        const auto colOrNull = [&](const char* name) -> std::string {
            return clipPropColumns.contains(name) ? name : "NULL";
        };
        const std::string propSql =
            "SELECT clip_id," + colOrNull("end_marker_ticks") + "," +
            colOrNull("signature_numerator") + "," + colOrNull("signature_denominator") + "," +
            colOrNull("scale_root") + "," + colOrNull("scale_id") + "," + colOrNull("scale_mask") +
            " FROM clip_properties";
        query(m, db, "clip_properties", propSql.c_str(),
              [&](const SQLite::Statement& st) {
                  if (const auto it = fadeClipOf.find(st.getColumn(0).getInt64()); it != fadeClipOf.end()) {
                      it->second->endMarkerTicks = optInt(st, 1);
                      it->second->signatureNumerator = optInt(st, 2);
                      it->second->signatureDenominator = optInt(st, 3);
                      it->second->scaleRoot = optInt(st, 4);
                      it->second->scaleId = optText(st, 5);
                      it->second->scaleMask = optInt(st, 6);
                  }
              });
    } else if (!clipPropColumns.empty()) {
        m.problems.push_back("clip_properties: missing clip_id column");
    }
    bool hasMidiClipPrograms = false;
    guarded(m, "midi_clip_programs", [&] { hasMidiClipPrograms = db.tableExists("midi_clip_programs"); });
    if (hasMidiClipPrograms)
        query(m,db,"midi_clip_programs","SELECT clip_id,bank,sub_bank,program FROM midi_clip_programs",
              [&](const SQLite::Statement& st) {
                  const auto it = fadeClipOf.find(st.getColumn(0).getInt64());
                  if (it != fadeClipOf.end() && it->second->kind == "midi")
                      it->second->midiProgram = {st.getColumn(1).getInt(), st.getColumn(2).getInt(), st.getColumn(3).getInt()};
              });
    query(m,db,"clip_playback_details","SELECT clip_id,in_tension,out_tension,content_offset_ns,loop_begin_ns,loop_end_ns,source_end_ns,in_begin_ns,in_end_ns,out_begin_ns,out_end_ns FROM clip_playback_details",
          [&](const SQLite::Statement& st) {
              if(const auto it=fadeClipOf.find(st.getColumn(0).getInt64());it!=fadeClipOf.end()) {
                  if(!st.getColumn(1).isNull())it->second->fadeInTension=st.getColumn(1).getDouble();
                  if(!st.getColumn(2).isNull())it->second->fadeOutTension=st.getColumn(2).getDouble();
                  it->second->contentOffsetNs=optInt(st,3);it->second->loopBeginNs=optInt(st,4);
                  it->second->loopEndNs=optInt(st,5);it->second->sourceEndNs=optInt(st,6);
                  for(std::size_t side=0;side<4;++side)it->second->fadeClockNs[side]=optInt(st,7+static_cast<int>(side));
              }
          });

    query(m,db,"clip_warp_fade_domains","SELECT clip_id,in_begin_ticks,in_end_ticks,out_begin_ticks,out_end_ticks FROM clip_warp_fade_domains",
          [&](const SQLite::Statement& st) {
              if(const auto it=fadeClipOf.find(st.getColumn(0).getInt64());it!=fadeClipOf.end())
                  for(std::size_t side=0;side<4;++side)it->second->fadeClockTicks[side]=optInt(st,1+static_cast<int>(side));
          });
    guarded(m, "clip_fade_shapes", [&] {
        for (auto& [clipId, shapes] : clip_fade_shapes::readProject(db))
            if (const auto target = fadeClipOf.find(clipId); target != fadeClipOf.end())
                target->second->manualFadeShapes.emplace(std::move(shapes));
    });

    std::map<std::int64_t, ClipWarpSettings> warpSettings;
    guarded(m, "clip_warp_settings", [&] { warpSettings = readClipWarpSettings(db); });
    bool hasClipRam = false;
    guarded(m, "clip_ram", [&] { hasClipRam = clipRamAvailable(store); });
    const std::string audioQuery =
          "SELECT clip_id, media_id, src_start_frames, src_len_frames, warp_enabled, "
          "       warp_mode, transpose_semis, formant_shift, reverse, channel_mode, length(warp_markers), "
          "       CASE WHEN typeof(warp_markers)='blob' AND length(warp_markers)<=67108864 THEN warp_markers END "
          + std::string(hasClipRam ? ",EXISTS(SELECT 1 FROM clip_ram r WHERE r.clip_id=audio_clips.clip_id)" : ",0") + " FROM audio_clips";
    query(m, db, "audio_clips", audioQuery.c_str(),
          [&](const SQLite::Statement& st) {
              AudioClip a;
              a.ramMode = flag(st, 12);
              a.clipId = st.getColumn(0).getInt64();
              if (auto it=warpSettings.find(a.clipId); it!=warpSettings.end()) a.warpSettings=it->second;
              a.mediaId = st.getColumn(1).getInt64();
              a.srcStartFrames = st.getColumn(2).getInt64();
              a.srcLenFrames = st.getColumn(3).getInt64();
              a.warpEnabled = flag(st, 4);
              a.warpMode = st.getColumn(5).getString();
              a.transposeSemis = st.getColumn(6).getDouble();
              a.formantShift = st.getColumn(7).getDouble();
              a.reverse = flag(st, 8);
              a.channelMode = st.getColumn(9).getInt64();
              if(!st.getColumn(10).isNull()) {
                  if(st.getColumn(11).isNull())m.problems.push_back("audio_clips#"+std::to_string(a.clipId)+": warp marker data exceeds the reader bound or has an invalid type");
                  else {
                      const auto column=st.getColumn(11);std::vector<std::byte> bytes(static_cast<std::size_t>(column.getBytes()));
                      if(!bytes.empty())std::memcpy(bytes.data(),column.getBlob(),bytes.size());
                      a.warpMarkers=std::move(bytes);
                  }
              }
              m.audioClips.push_back(std::move(a));
          });

    query(m, db, "markers",
          "SELECT m.id, m.time_base, m.pos_ticks, m.pos_ns, m.length_ticks, m.length_ns, "
          "       m.name, m.color, m.kind, COALESCE(d.note,''), COALESCE(d.prompt,'') FROM markers m LEFT JOIN marker_details d ON d.marker_id=m.id",
          [&](const SQLite::Statement& st) {
              Marker k;
              k.id = st.getColumn(0).getInt64();
              k.timeBase = st.getColumn(1).getInt64();
              k.posTicks = optInt(st, 2);
              k.posNs = optInt(st, 3);
              k.lengthTicks = optInt(st, 4);
              k.lengthNs = optInt(st, 5);
              k.name = st.getColumn(6).getString();
              k.color = optInt(st, 7);
              k.kind = st.getColumn(8).getString();
              k.note = st.getColumn(9).getString();k.prompt = st.getColumn(10).getString();
              m.markers.push_back(std::move(k));
          });

    query(m, db, "media_files",
          "SELECT id, hash_blake3, orig_name, rel_path, sample_rate, channels, "
          "       frames, format, bit_depth, embedded, missing FROM media_files",
          [&](const SQLite::Statement& st) {
              Media f;
              f.id = st.getColumn(0).getInt64();
              f.hashBlake3 = st.getColumn(1).getString();
              f.origName = st.getColumn(2).getString();
              f.relPath = optText(st, 3);
              f.sampleRate = optInt(st, 4);
              f.channels = optInt(st, 5);
              f.frames = optInt(st, 6);
              f.format = st.getColumn(7).getString();
              f.bitDepth = optInt(st, 8);
              f.embedded = flag(st, 9);
              f.missing = flag(st, 10);
              m.media.push_back(std::move(f));
          });

    std::map<std::int64_t,std::string> keyTaps;
    bool hasKeyTaps = false;
    guarded(m, "routing_key_taps", [&] { hasKeyTaps = db.tableExists("routing_key_taps"); });
    if(hasKeyTaps)
        query(m,db,"routing_key_taps","SELECT routing_id,tap FROM routing_key_taps",
              [&](const SQLite::Statement& st){keyTaps.emplace(st.getColumn(0).getInt64(),st.getColumn(1).getString());});
    bool allowMpe = false;
    guarded(m, "routing", [&] { allowMpe = midiMpeRoutingAvailable(store); });
    query(m, db, "routing",
          "SELECT id, src_kind, src_id, dst_kind, dst_id, kind, ord, gain_db, "
          "       pan, pre_fader, enabled, origin, channel_map FROM routing",
          [&](const SQLite::Statement& st) {
              Routing r;
              r.id = st.getColumn(0).getInt64();
              r.srcKind = st.getColumn(1).getString();
              r.srcId = st.getColumn(2).getInt64();
              r.dstKind = st.getColumn(3).getString();
              r.dstId = st.getColumn(4).getInt64();
              r.kind = st.getColumn(5).getString();
              r.ord = st.getColumn(6).getInt64();
              r.gainDb = st.getColumn(7).getDouble();
              r.pan = st.getColumn(8).getDouble();
              r.preFader = flag(st, 9);
              r.enabled = flag(st, 10);
              r.origin = st.getColumn(11).getString();
              if (r.srcKind == "track" && r.dstKind == "hw_out" && r.dstId == 0 && r.kind == "main") {
                  const auto data = st.getColumn(12);
                  if (data.isBlob() && data.getBytes() > 0) {
                      r.midiOutput = decodeMidiOutput({static_cast<const std::byte*>(data.getBlob()),
                          static_cast<std::size_t>(data.getBytes())}, allowMpe);
                  }
              }
              if (const auto tap = individualTaps.find(r.id); tap != individualTaps.end())
                  r.sendTap = tap->second;
              if(const auto tap=keyTaps.find(r.id);tap!=keyTaps.end())r.keyTap=tap->second;
              if(r.kind=="send" && r.dstKind=="track")if(const auto tap=returnTaps.find(r.dstId);tap!=returnTaps.end() && tap->second.explicitChoice) {
                  if(r.preFader!=tap->second.preFader)r.storedPreFader=r.preFader;
                  r.preFader=tap->second.preFader;
              }

              m.routing.push_back(std::move(r));
          });

    // --- the device tables (ADR-0122) -----------------------------------
    //
    // Ordered where the consumer walks in order: chains by (track, ord, id),
    // devices by (chain, ord, id). A session builds a track's chain by
    // walking these as read, so the ORDER BY is part of the contract, not a
    // nicety -- see `Session::chainFor`.
    query(m, db, "plugin_refs",
          "SELECT id, format, uid, vendor, name, version, subtype, path_hint, "
          "       is_shell, shell_id FROM plugin_refs ORDER BY id",
          [&](const SQLite::Statement& st) {
              PluginRef r;
              r.id = st.getColumn(0).getInt64();
              r.format = st.getColumn(1).getString();
              r.uid = st.getColumn(2).getString();
              r.vendor = st.getColumn(3).getString();
              r.name = st.getColumn(4).getString();
              if (r.name == kLegacyBuiltinEqName)
                  r.name = builtinDisplayName(r.format, r.uid, r.name);
              r.version = st.getColumn(5).getString();
              r.subtype = st.getColumn(6).getString();
              r.pathHint = st.getColumn(7).getString();
              r.isShell = flag(st, 8);
              r.shellId = optInt(st, 9);
              m.pluginRefs.push_back(std::move(r));
          });

    // Staged tables are optional: chain mix (1.43), chain colour (1.42), and
    // drum rack pads/returns (1.44). A missing one reads as no row.
    bool hasChainMix = false, hasChainColor = false;
    guarded(m, "device_chains", [&] {
        hasChainMix = db.tableExists("rack_chain_mix");
        hasChainColor = db.tableExists("device_chain_colors");
        m.drumRackStorage = db.tableExists("rack_drum_chains");
    });
    std::string chainSql =
        "SELECT c.id, parent_device_id, track_id, ord, name, muted, soloed, key_zone, vel_zone, chain_zone, ";
    chainSql += hasChainMix ? "coalesce(m.volume_db,0), coalesce(m.pan,0), " : "0, 0, ";
    chainSql += hasChainColor ? "col.color" : "NULL";
    if (m.drumRackStorage) chainSql += ", d.chain_id, d.receive_note, d.play_note, d.choke_group, d.is_return";
    chainSql += " FROM device_chains c ";
    if (hasChainMix) chainSql += "LEFT JOIN rack_chain_mix m ON m.chain_id=c.id ";
    if (hasChainColor) chainSql += "LEFT JOIN device_chain_colors col ON col.chain_id=c.id ";
    if (m.drumRackStorage) chainSql += "LEFT JOIN rack_drum_chains d ON d.chain_id=c.id ";
    chainSql += "ORDER BY track_id, parent_device_id, ord, c.id";
    query(m, db, "device_chains", chainSql.c_str(),
          [&](const SQLite::Statement& st) {
              DeviceChain c;
              c.id = st.getColumn(0).getInt64();
              c.parentDeviceId = optInt(st, 1);
              c.trackId = optInt(st, 2);
              c.ord = st.getColumn(3).getInt64();
              c.name = st.getColumn(4).getString();
              c.muted = flag(st, 5);
              c.soloed = flag(st, 6);
              const auto readZone = [&](int index, const char *name) -> std::optional<rack::Zone> {
                  const auto value = st.getColumn(index);
                  if (value.isNull())
                      return rack::Zone{};
                  if (value.getType() == SQLITE_BLOB && value.getBytes() == 4) {
                      const auto *bytes = static_cast<const std::byte *>(value.getBlob());
                      if (const auto zone = rack::decodeZone({bytes, 4}))
                          return zone;
                  }
                  m.problems.push_back("device_chains#" + std::to_string(c.id) +
                                       ": invalid " + name + " zone");
                  return {};
              };
              c.zones.key = readZone(7, "key");
              c.zones.velocity = readZone(8, "velocity");
              c.zones.selector = readZone(9, "chain_zone");
              c.volumeDb = st.getColumn(10).getDouble();
              c.pan = st.getColumn(11).getDouble();
              c.color = optInt(st, 12);
              if (m.drumRackStorage && !st.getColumn(13).isNull())
                  c.drum = rack::DrumMapping{optInt(st, 14), optInt(st, 15), optInt(st, 16), flag(st, 17)};
              m.deviceChains.push_back(std::move(c));
          });

    bool hasRackChainSends = false;
    if (m.drumRackStorage)
        guarded(m, "rack_chain_sends", [&] { hasRackChainSends = db.tableExists("rack_chain_sends"); });
    if (m.drumRackStorage && hasRackChainSends) {
        std::map<std::int64_t, DeviceChain*> branches;
        for (auto& branch : m.deviceChains)
            if (branch.drum && branch.parentDeviceId) branches.emplace(branch.id, &branch);
        query(m, db, "rack_chain_sends",
              "SELECT id,chain_id,return_chain_id,return_track_id,gain_db FROM rack_chain_sends ORDER BY id",
              [&](const SQLite::Statement& st) {
                  const DrumSend send{st.getColumn(0).getInt64(), optInt(st, 2), optInt(st, 3), st.getColumn(4).getDouble()};
                  const auto source = branches.find(st.getColumn(1).getInt64());
                  const auto target = send.returnChain ? branches.find(*send.returnChain) : branches.end();
                  if (source != branches.end()) {
                      auto& branch = *source->second;
                      if (!branch.drum->isReturn && target != branches.end() && target->second->drum->isReturn &&
                          target->second->parentDeviceId == branch.parentDeviceId && !send.returnTrack) {
                          branch.drumSends.push_back(send);
                          return;
                      }
                      if (branch.drum->isReturn && !send.returnChain && send.returnTrack && branch.drumSends.empty() &&
                          trackById.contains(*send.returnTrack) && trackById.at(*send.returnTrack)->kind == "return") {
                          branch.drumSends.push_back(send);
                          return;
                      }
                  }
                  m.problems.push_back("rack_chain_sends#" + std::to_string(send.id) + ": invalid drum send endpoints");
              });
    }

    query(m, db, "devices",
          "SELECT id, chain_id, ord, plugin_ref_id, name, enabled, is_rack, "
          "       rack_kind, preset_name, latency_samples, remote_host_id, "
          "       always_process, missing FROM devices ORDER BY chain_id, ord, id",
          [&](const SQLite::Statement& st) {
              Device d;
              d.id = st.getColumn(0).getInt64();
              d.chainId = st.getColumn(1).getInt64();
              d.ord = st.getColumn(2).getInt64();
              d.pluginRefId = optInt(st, 3);
              d.name = st.getColumn(4).getString();
              d.enabled = flag(st, 5);
              d.isRack = flag(st, 6);
              d.rackKind = optText(st, 7);
              d.presetName = st.getColumn(8).getString();
              if (d.pluginRefId && (d.name == kLegacyBuiltinEqName || d.presetName == kLegacyBuiltinEqName)) {
                  const auto ref = std::ranges::lower_bound(m.pluginRefs, *d.pluginRefId, {}, &PluginRef::id);
                  if (ref != m.pluginRefs.end() && ref->id == *d.pluginRefId) {
                      d.name = builtinDisplayName(ref->format, ref->uid, d.name);
                      d.presetName = builtinDisplayName(ref->format, ref->uid, d.presetName);
                  }
              }
              d.latencySamples = st.getColumn(9).getInt64();
              d.remoteHostId = optInt(st, 10);
              d.alwaysProcess = flag(st, 11);
              d.missing = flag(st, 12);
              m.devices.push_back(std::move(d));
          });

    query(m, db, "plugin_params",
          "SELECT device_id, param_id, name, normalized_value, real_value, "
          "       display, unit, flags FROM plugin_params ORDER BY device_id, param_id",
          [&](const SQLite::Statement& st) {
              PluginParam p;
              p.deviceId = st.getColumn(0).getInt64();
              p.paramId = st.getColumn(1).getString();
              p.name = st.getColumn(2).getString();
              p.normalized = st.getColumn(3).getDouble();
              if (!st.getColumn(4).isNull()) p.real = st.getColumn(4).getDouble();
              p.display = st.getColumn(5).getString();
              p.unit = st.getColumn(6).getString();
              p.flags = st.getColumn(7).getInt64();
              m.pluginParams.push_back(std::move(p));
          });

    query(m, db, "plugin_state",
          "SELECT device_id, stream_role, state_hash, format_hint "
          "FROM plugin_state ORDER BY device_id, stream_role",
          [&](const SQLite::Statement& st) {
              PluginState s;
              s.deviceId = st.getColumn(0).getInt64();
              s.role = st.getColumn(1).getString();
              s.hash = st.getColumn(2).getString();
              s.formatHint = st.getColumn(3).getString();
              m.pluginState.push_back(std::move(s));
          });

    query(m, db, "group_summing",
          "SELECT track_id, enabled, flavor, drive_db FROM group_summing ORDER BY track_id",
          [&](const SQLite::Statement& st) {
              GroupSumming g;
              g.trackId = st.getColumn(0).getInt64();
              g.enabled = st.getColumn(1).getInt() != 0;
              g.flavor = st.getColumn(2).getString();
              g.driveDb = st.getColumn(3).getDouble();
              m.summing.push_back(std::move(g));
          });

    query(m, db, "device_panels",
          "SELECT device_id FROM device_panels ORDER BY device_id",
          [&](const SQLite::Statement& st) {
              DevicePanel p;
              p.deviceId = st.getColumn(0).getInt64();
              m.devicePanels.push_back(std::move(p));
          });
    query(m, db, "device_panel_params",
          "SELECT device_id, param_id FROM device_panel_params ORDER BY device_id, ord",
          [&](const SQLite::Statement& st) {
              const std::int64_t dev = st.getColumn(0).getInt64();
              for (DevicePanel& p : m.devicePanels)
                  if (p.deviceId == dev) { p.params.push_back(st.getColumn(1).getString()); break; }
          });

    bool hasDeviceMpeZones = false;
    guarded(m, "device_mpe_zones", [&] { hasDeviceMpeZones = db.tableExists("device_mpe_zones"); });
    if (hasDeviceMpeZones)
        query(m, db, "device_mpe_zones", "SELECT device_id,zone,members FROM device_mpe_zones ORDER BY device_id",
              [&](const SQLite::Statement& st) {
                  const auto zone = st.getColumn(1).getString();
                  const auto count = st.getColumn(2).getInt64();
                  if ((zone != "lower" && zone != "upper") || count < 1 || count > 15) {
                      m.problems.push_back("Invalid device MPE zone");
                      return;
                  }
                  m.deviceMpeZones.emplace(st.getColumn(0).getInt64(),
                      engine::MpeOutputZone{zone == "upper", static_cast<std::uint8_t>(count)});
              });
    guarded(m, "device_panel_axes", [&] { m.hasPanelAxesTable = db.tableExists("device_panel_axes"); });
    if (m.hasPanelAxesTable)
        query(m, db, "device_panel_axes",
              "SELECT device_id,x_param_id,y_param_id FROM device_panel_axes ORDER BY device_id",
              [&](const SQLite::Statement& st) {
                  auto& axes = m.panelAxes[st.getColumn(0).getInt64()];
                  if (!st.getColumn(1).isNull()) axes[0] = st.getColumn(1).getString();
                  if (!st.getColumn(2).isNull()) axes[1] = st.getColumn(2).getString();
              });

    query(m, db, "device_expression_routes",
          "SELECT device_id, route FROM device_expression_routes ORDER BY device_id",
          [&](const SQLite::Statement& st) {
              DeviceRoute r;
              r.deviceId = st.getColumn(0).getInt64();
              r.route = st.getColumn(1).getString();
              m.deviceRoutes.push_back(std::move(r));
          });

    // Always present: Store::open upgrades an older file for writing, and
    // stands in an empty table for a read-only one (ADR-0144).
    query(m, db, "remarks",
          "SELECT id, target_kind, target_id, param_id, author, actor_detail, text, "
          "       created_utc, resolved FROM remarks",
          [&](const SQLite::Statement& st) {
              Remark r;
              r.id = st.getColumn(0).getInt64();
              r.targetKind = st.getColumn(1).getString();
              r.targetId = st.getColumn(2).getInt64();
              r.paramId = optText(st, 3);
              r.author = st.getColumn(4).getString();
              r.actorDetail = st.getColumn(5).getString();
              r.text = st.getColumn(6).getString();
              r.createdUtc = st.getColumn(7).getInt64();
              r.resolved = flag(st, 8);
              m.remarks.push_back(std::move(r));
          });

    // Automation (ADR-0159): the lanes, then each stream through the Store's
    // accessor, the one place that knows how a lane's blob is addressed.
    query(m, db, "automation_lanes",
          "SELECT id, owner_kind, owner_id, param_ref, param_name, time_base, value_domain, "
          "       unit, default_value, min_value, max_value, enabled, "
          "       EXISTS(SELECT 1 FROM extensions e WHERE e.ns='org.adidaw.builtin.auto-filter' "
          "         AND e.key='type_11' AND e.scope_kind='automation_lane' AND e.scope_id=automation_lanes.id) "
          "FROM automation_lanes ORDER BY id",
          [&](const SQLite::Statement& st) {
              AutomationLane l;
              l.id = st.getColumn(0).getInt64();
              l.ownerKind = st.getColumn(1).getString();
              l.ownerId = st.getColumn(2).getInt64();
              l.paramRef = st.getColumn(3).getString();
              l.paramName = st.getColumn(4).getString();
              l.timeBase = st.getColumn(5).getInt64();
              l.valueDomain = st.getColumn(6).getString();
              l.unit = st.getColumn(7).getString();
              l.defaultValue = st.getColumn(8).getDouble();
              if (!st.getColumn(9).isNull()) l.minValue = st.getColumn(9).getDouble();
              if (!st.getColumn(10).isNull()) l.maxValue = st.getColumn(10).getDouble();
              l.enabled = flag(st, 11);
              l.filterType11 = flag(st, 12);
              m.automationLanes.push_back(std::move(l));
          });
    std::vector<AutomationData> keys;
    query(m, db, "automation_data",
          "SELECT lane_id, clip_id, id FROM automation_data ORDER BY lane_id, IFNULL(clip_id, -1)",
          [&](const SQLite::Statement& st) {
              AutomationData d;
              d.laneId = st.getColumn(0).getInt64();
              d.clipId = optInt(st, 1);
              d.id = st.getColumn(2).getInt64();
              keys.push_back(std::move(d));
          });
    for (AutomationData& d : keys) {
        auto blob = store.getAutomationData(d.laneId, d.clipId);
        if (!blob) {
            m.problems.push_back("automation_data: lane " + std::to_string(d.laneId) + " could not be read");
            continue;
        }
        d.blob = std::move(*blob);
        m.automationData.push_back(std::move(d));
    }

    guarded(m, "event_streams controllers", [&] {
        auto controllerRows = controllers::readLanes(store);
        if (!controllerRows.ok)
            m.problems.push_back("event_streams controllers: " + controllerRows.error);
        for (const auto &lane : controllerRows.lanes)
            if (!lane.error.empty())
                m.problems.push_back("event_streams controller " + std::to_string(lane.id) + ": " + lane.error);
        m.controllers = std::move(controllerRows.lanes);
    });

    // Notes come through the Store's blob accessors rather than a SELECT,
    // because ADR-0009's granularity rule lives there and this should not be a
    // second place that knows how an event stream is addressed.
    for (const Clip& c : m.clips)
        if (c.kind == "midi") readClipNotes(m, store, c.id);
    for (const Clip& c : m.slotClips)
        if (c.kind == "midi") readClipNotesInto(store, c.id, m.slotNotes, m.slotProblems);

    query(m,db,"automation_segment_ranges",
          "SELECT id,data_id,clip_id,record_index,progress_begin,progress_end,source_first,source_last FROM automation_segment_ranges ORDER BY data_id,record_index",
          [&](const SQLite::Statement& st) {
              AutomationSegmentRange range;
              range.id=st.getColumn(0).getInt64();range.dataId=st.getColumn(1).getInt64();range.clipId=optInt(st,2);
              range.recordIndex=st.getColumn(3).getInt64();range.progressBegin=st.getColumn(4).getDouble();range.progressEnd=st.getColumn(5).getDouble();
              range.sourceFirst=st.getColumn(6).getDouble();range.sourceLast=st.getColumn(7).getDouble();
              m.automationSegmentRanges.push_back(range);
          });

    if (pitchEdits) guarded(m, "clip_pitch_edits", [&] { *pitchEdits = clip_edit::readProjectPitchEdits(store); });
    if (extractions) *extractions = readPitchExtractionRows(db);

    if (txn) {
        try {
            txn->commit();   // a read transaction: commit and rollback are the same
        } catch (const std::exception&) {
        }
    }

    return m;
}

Model readModel(const Store& store) { return readModel(store, nullptr, nullptr); }

Model readModel(const Store& store, clip_edit::ProjectPitchEditsRead& edits, PitchExtractionRows& extractions) {
    return readModel(store, &edits, &extractions);
}

}  // namespace adi::rows
