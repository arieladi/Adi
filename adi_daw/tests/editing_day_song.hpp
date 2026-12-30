// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/audio/warp.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/row_capture.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/automation_edits.hpp"
#include "adi/check.hpp"
#include "adi/clip_volume.hpp"
#include "adi/edit_time.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/engine/session.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/store.hpp"
#include "adi/warp_commands.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace day {
using namespace adi;
namespace fs = std::filesystem;
using Id = std::int64_t;
constexpr Id beat = 5765760;
constexpr int frames = 12000;

struct Failure : std::runtime_error {
    std::string key;
    Failure(std::string tag, const std::string& detail)
        : std::runtime_error(tag + " " + detail), key(std::move(tag)) {}
};
inline void need(bool ok, const std::string& key, const std::string& why = {}) {
    if (!ok) throw Failure(key, why);
}

// Like test_history_retention_fuzz, compare storage class, binary64 bits and
// every BLOB byte. Sort entire rows so composite keys and insertion order are safe.
using Row = std::map<std::string, std::string>;
using Rows = std::vector<Row>;
using Tables = std::map<std::string, Rows>;
inline Rows readRows(Store& song, const std::string& sql,
                     const std::set<std::string>& omit = {}) {
    SQLite::Statement q(song.db(), sql);
    Rows rows;
    while (q.executeStep()) {
        auto& row = rows.emplace_back();
        for (int i = 0; i < q.getColumnCount(); ++i) {
            const std::string name = q.getColumnName(i);
            if (omit.contains(name)) continue;
            const auto cell = q.getColumn(i);
            auto& value = row[name];
            switch (cell.getType()) {
            case SQLITE_NULL: value = "N"; break;
            case SQLITE_INTEGER: value = "I" + std::to_string(cell.getInt64()); break;
            case SQLITE_FLOAT:
                value = "F" + std::to_string(std::bit_cast<std::uint64_t>(cell.getDouble()));
                break;
            case SQLITE_TEXT: value = "T" + cell.getString(); break;
            case SQLITE_BLOB:
                value = "B";
                if (cell.getBytes() > 0)
                    value.append(static_cast<const char*>(cell.getBlob()),
                                 static_cast<std::size_t>(cell.getBytes()));
                break;
            default: throw Failure("SQL storage class", name);
            }
        }
    }
    std::sort(rows.begin(), rows.end());
    return rows;
}
inline Tables material(Store& song, bool relocating = false) {
    Tables result;
    SQLite::Statement list(song.db(), "SELECT name FROM sqlite_master WHERE type='table'");
    while (list.executeStep()) {
        const auto name = list.getColumn(0).getString();
        if (name.starts_with("history_") || name.starts_with("op_") ||
            name.starts_with("sqlite_") || name == "ops" || name == "session_lock" ||
            name == "adi_meta" || name == "agent_requests") continue;
        auto& rows = result[name];
        rows = readRows(song, "SELECT * FROM \"" + name + "\"");
        if (relocating && name == "media_files") {
            for (auto& row : rows) {
                row.erase("rel_path");
                row.erase("abs_path_hint");
            }
            std::sort(rows.begin(), rows.end());
        }
    }
    return result;
}
inline void same(const Tables& want, const Tables& got, const std::string& action) {
    for (const auto& [name, rows] : want) {
        const auto key = action + "/" + name;
        need(got.contains(name), key, "missing table");
        const auto& actual = got.at(name);
        need(rows.size() == actual.size(), key, "expected " + std::to_string(rows.size()) +
             " rows, got " + std::to_string(actual.size()));
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (rows[i] == actual[i]) continue;
            for (const auto& [column, value] : rows[i])
                need(actual[i].contains(column) && actual[i].at(column) == value,
                     key + "/" + column, "row " + std::to_string(i));
            throw Failure(key, "extra column");
        }
    }
    need(want.size() == got.size(), action, "extra table");
}

inline std::unique_ptr<Store> openSong(const fs::path& file, bool create = false) {
    StoreError error{};
    auto song = create ? Store::create(file, error) : Store::open(file, error);
    need(song && !song->readOnly(), "writable song", toString(error));
    return song;
}

inline void seedSong(Store& song, std::uint64_t seed) {
    auto& db = song.db();
    db.exec(R"(
        UPDATE project SET sample_rate=48000;
        INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120),(2,46126080,128);
        INSERT INTO time_signature_map VALUES(1,0,4,4),(2,46126080,3,4);
        INSERT INTO tracks(id,kind,name,parent_id,index_in_parent) VALUES
          (3,'group','Band',NULL,0),(1,'audio','Loops',3,0),(2,'midi','Keys',3,1),
          (4,'return','Bus',NULL,1),(5,'audio','Print',NULL,2),(9,'master','Main',NULL,3);
        INSERT INTO mixer_strip(track_id) SELECT id FROM tracks;
        -- ADR-0174 restores defaults on first Undo. Start with that row
        -- so strict physical equality also applies to the group drive.
        INSERT INTO group_summing(track_id) VALUES(3);
        INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind) VALUES
          (1,'track',1,'track',3,'main'),(2,'track',2,'track',3,'main'),
          (3,'track',3,'track',9,'main'),(4,'track',4,'track',9,'main'),
          (5,'track',5,'track',9,'main'),(6,'track',1,'track',4,'send');
        INSERT INTO device_chains(id,track_id) VALUES(1,4);
        INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES(1,1,0,'Rack',1,'effect');
        INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES(2,1,0,'A'),(3,1,1,'B');
        INSERT INTO lanes(id,track_id,ord,name) VALUES(1,1,0,'First take'),(2,1,1,'Second take');
        INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks,lane_id) VALUES
          (1,1,'audio','Groove',0,2882880,NULL),(2,2,'midi','Chords',0,23063040,NULL),
          (3,1,'audio','A',5765760,2882880,1),(4,1,'audio','B',5765760,2882880,2),
          (5,5,'audio','Pulse',0,2882880,NULL);
        INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,unit,min_value,max_value)
          VALUES(1,'track',1,'volume','real','dB',-150,6);
    )");
    NoteRecord n{};
    n.key = static_cast<std::uint8_t>(48 + seed % 24);
    n.vel_on = 96;
    n.dur_ticks = beat / 2;
    n.probability = 10000;
    n.note_id = 1;
    std::vector<NoteRecord> notes{n};
    n.note_id = UINT64_MAX - 4;
    n.start_ticks = beat;
    notes.push_back(n);
    need(song.putEventStream(2, "notes", writeStream<NoteRecord>(FourCC::Notes, notes)), "seed notes");
    const std::vector<AutomationPoint> points{{0,-4,0,1,0,0,1},{beat,-10,0,1,0,0,2}};
    const auto data = writeStream<AutomationPoint>(FourCC::Automation, points);
    SQLite::Statement lane(db, "INSERT INTO automation_data(id,lane_id,data) VALUES(1,1,?)");
    lane.bind(1, data.data(), static_cast<int>(data.size()));
    lane.exec();

    const auto root = song.path().parent_path();
    fs::create_directories(root / "audio");
    for (int id : {1, 2}) {
        const auto file = fs::path("audio") / (std::to_string(id) + ".wav");
        audio::WavWriter writer(root / file, 48000, 1, audio::WavFormat::Float32);
        std::vector<float> samples(frames);
        const auto period = static_cast<std::size_t>(41 + seed % 13) + static_cast<std::size_t>(id);
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = (static_cast<float>(i % period) - 24.f) / 512.f;
        writer.write(samples.data(), frames);
        writer.close();
        OpRequest capture;
        const auto prepared = media::prepareImport(song, file, id, 1, capture);
        need(prepared.ok, "capture sample", prepared.error);
        // Initial rows are the root. Do not create a hidden first Undo step.
        OpContext context{song, db};
        std::string error;
        const auto* descriptor = OpRegistry::instance().find(capture.opType);
        need(descriptor && descriptor->apply(context, capture.payload, error), "seed sample", error);
    }
    db.exec("INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES"
            "(1,1,12000),(3,2,12000),(4,1,12000),(5,2,12000)");
    const std::vector<WarpMarker> anchors{{0,0},{frames/2,beat/4},{frames,beat/2}};
    const auto warp = audio::writeWarpMap(anchors, frames);
    need(bool(warp), "seed warp");
    SQLite::Statement update(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode=?,warp_markers=? WHERE clip_id=1");
    update.bind(1, audio::warpModeName(audio::WarpMode::RePitch));
    update.bind(2, warp.bytes.data(), static_cast<int>(warp.bytes.size()));
    update.exec();
    db.exec("INSERT INTO clip_beat_origins VALUES(1,960);"
            "INSERT INTO clip_warp_settings(clip_id,preserve,loop_mode,transient_envelope) VALUES(1,8,1,40)");
}

inline std::string bytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    need(bool(input), "read saved file");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
inline std::string sample(Store& song, Id mediaId) {
    const auto row = detail::captureRow(song.db(), "media_files", "id", mediaId);
    need(row.has_value(), "missing media");
    std::string error;
    const auto file = media::resolveMedia(media::projectFolder(song), *row, error);
    need(!file.empty(), "resolve sample", error);
    return bytes(file);
}
inline std::vector<std::string> samples(Store& song) {
    SQLite::Statement q(song.db(), "SELECT id FROM media_files ORDER BY id");
    std::vector<std::string> result;
    while (q.executeStep()) result.push_back(sample(song, q.getColumn(0).getInt64()));
    return result;
}

inline void integrity(Store& song, bool files = false) {
    const auto report = checkProject(song, files);
    for (const auto& finding : report.findings)
        need(finding.severity != Severity::Error, "integrity/" + finding.code,
             finding.where + " " + finding.detail);
    auto& db = song.db();
    SQLite::Statement fk(db, "PRAGMA foreign_key_check");
    need(!fk.executeStep(), "foreign key");
    const auto none = [&](const char* query, const char* label) {
        SQLite::Statement bad(db, query);
        need(!bad.executeStep(), label);
    };
    none("SELECT 1 FROM clips c LEFT JOIN lanes l ON l.id=c.lane_id WHERE "
         "(c.lane_id IS NOT NULL AND l.track_id IS NOT c.track_id) OR "
         "coalesce(pos_ticks,pos_ns)<0 OR coalesce(length_ticks,length_ns,0)<=0 OR "
         "(loop_enabled AND (loop_start_ticks<0 OR coalesce(loop_len_ticks,0)<=0))", "clip bounds");
    none("SELECT 1 FROM audio_clips a JOIN media_files m ON m.id=a.media_id WHERE "
         "a.src_start_frames<0 OR a.src_len_frames<=0 OR a.src_start_frames>m.frames-a.src_len_frames",
         "sample bounds");
    // This generator uses musical main lanes with Delete Overlaps on.
    // Separate take lanes may overlap each other and the main lane.
    none("SELECT 1 FROM clips a JOIN clips b ON a.id<b.id AND a.track_id=b.track_id "
         "AND a.lane_id IS b.lane_id WHERE a.pos_ticks<b.pos_ticks+b.length_ticks "
         "AND b.pos_ticks<a.pos_ticks+a.length_ticks", "same lane overlap");
    SQLite::Statement notes(db, "SELECT c.id,c.length_ticks FROM clips c JOIN event_streams e "
                                "ON e.clip_id=c.id WHERE e.stream_kind='notes'");
    while (notes.executeStep()) {
        const auto data = song.getEventStream(notes.getColumn(0).getInt64(), "notes");
        need(data.has_value(), "note stream");
        const auto records = StreamReader<NoteRecord>(*data, FourCC::Notes).all();
        need(records.has_value(), "decode notes");
        const Id length = notes.getColumn(1).getInt64();
        std::set<std::uint64_t> ids;
        for (const auto& n : *records)
            need(n.key <= 127 && n.vel_on > 0 && n.vel_on <= 127 && n.vel_off <= 127 &&
                 n.channel < 16 && n.probability <= 10000 && n.start_ticks >= 0 &&
                 n.dur_ticks > 0 && n.start_ticks <= length - n.dur_ticks &&
                 ids.insert(n.note_id).second, "note bounds");
    }
    SQLite::Statement curves(db, "SELECT d.data,l.min_value,l.max_value,c.length_ticks FROM "
        "automation_data d JOIN automation_lanes l ON l.id=d.lane_id LEFT JOIN clips c ON c.id=d.clip_id");
    while (curves.executeStep()) {
        const auto cell = curves.getColumn(0);
        const std::span data(static_cast<const std::byte*>(cell.getBlob()),
                             static_cast<std::size_t>(cell.getBytes()));
        const auto points = StreamReader<AutomationPoint>(data, FourCC::Automation).all();
        need(points.has_value(), "decode automation");
        Id last = 0;
        for (const auto& p : *points) {
            need(p.time >= last && std::isfinite(p.value) && std::isfinite(p.tension) &&
                 (curves.isColumnNull(1) || p.value >= curves.getColumn(1).getDouble()) &&
                 (curves.isColumnNull(2) || p.value <= curves.getColumn(2).getDouble()) &&
                 (curves.isColumnNull(3) || p.time <= curves.getColumn(3).getInt64()), "point bounds");
            last = p.time;
        }
    }
    SQLite::Statement mediaFrames(db, "SELECT m.frames FROM audio_clips a JOIN media_files m "
                                      "ON m.id=a.media_id WHERE a.clip_id=?");
    for (const auto& [clip, envelope] : clip_volume::readProject(song)) {
        mediaFrames.bind(1, clip);
        need(mediaFrames.executeStep() && !mediaFrames.isColumnNull(0) && mediaFrames.getColumn(0).getInt64() > 0,
             "volume clip media", std::to_string(clip));
        const auto maxFrame = static_cast<double>(mediaFrames.getColumn(0).getInt64());
        mediaFrames.reset();
        double previous = -1;
        for (const auto& point : envelope) {
            need(point.sourceFrame >= 0 && point.sourceFrame > previous && point.sourceFrame <= maxFrame &&
                 point.db >= clip_volume::kMinDb && point.db <= clip_volume::kMaxDb &&
                 std::isfinite(point.tension), "volume point bounds", std::to_string(clip));
            previous = point.sourceFrame;
        }
    }
    SQLite::Statement maps(db, "SELECT warp_markers,src_len_frames FROM audio_clips WHERE warp_enabled");
    while (maps.executeStep()) {
        const auto cell = maps.getColumn(0);
        const std::span data(static_cast<const std::byte*>(cell.getBlob()),
                             static_cast<std::size_t>(cell.getBytes()));
        need(bool(audio::readWarpMap(data, static_cast<std::uint64_t>(maps.getColumn(1).getInt64()))),
             "warp bounds");
    }
}

using Audio = std::vector<std::uint32_t>;
inline Audio render(Store& song) {
    Audio audio;
    // Paste destinations can be many minutes apart. Visit every occupied
    // audio span in transport order without walking the intervening silence.
    edit::TimeMap clock(song.db(), edit::TimeMap::Prelude::Playback);
    SQLite::Statement clips(song.db(), "SELECT pos_ticks,max(length_ticks) FROM clips WHERE "
                                      "kind='audio' AND lane_id IS NULL GROUP BY pos_ticks ORDER BY pos_ticks");
    std::vector<std::pair<Id,int>> spans;
    while (clips.executeStep()) {
        const Id tick = clips.getColumn(0).getInt64();
        const Id length = clips.getColumn(1).getInt64();
        const auto count = std::ceil(48000.0 * clock.durationSeconds(tick, length));
        need(count > 0 && count <= 48000, "unexpected audio extent");
        spans.emplace_back(std::llround(clock.seconds(tick) * 48000.0), static_cast<int>(count));
    }
    for (const int block : {64, 512}) {
        engine::Session session;
        engine::SessionSpec spec{2, 48000, block};
        spec.offline = true;
        spec.performanceState = false;
        session.graph().setFadeFrames(0);
        need(session.load(song, {}, spec), "load renderer", session.error());
        std::array<float,512> left{}, right{};
        float* out[]{left.data(), right.data()};
        engine::AudioIo io{};
        io.out = out;
        io.numOut = 2;
        for (const auto& [start, count] : spans) {
            session.transport().locate(start);
            session.transport().play();
            need(session.clips() && session.clips()->prime(), "prime samples");
            for (int offset = 0; offset < count; offset += block) {
                io.frames = (std::min)(block, count - offset);
                session.process(io);
                io.streamTimeSamples += io.frames;
                for (int i = 0; i < io.frames; ++i)
                    for (auto* channel : out) {
                        if (!std::isfinite(channel[i])) throw Failure("nonfinite audio", std::to_string(start));
                        audio.push_back(std::bit_cast<std::uint32_t>(channel[i]));
                    }
            }
        }
    }
    return audio;
}

inline std::string savedBytes(std::unique_ptr<Store>& song) {
    const auto file = song->path();
    need(song->close(), "save song", song->lastError());
    song.reset();
    auto data = bytes(file);
    auto wal = file;
    wal += "-wal";
    need(data.size() >= 100 && !fs::exists(wal), "self-contained song");
    // Entering and leaving WAL mode increments SQLite's file change
    // counter and its version-valid-for copy. Compare all other bytes.
    data.replace(24, 4, 4, '\0');
    data.replace(92, 4, 4, '\0');
    song = openSong(file);
    return data;
}
inline void roundTrip(std::unique_ptr<Store>& song, const Audio& heard) {
    const auto original = material(*song);
    const auto pcm = samples(*song);
    const auto file = savedBytes(song);
    same(original, material(*song), "reopen");
    need(samples(*song) == pcm && render(*song) == heard, "reopen sound");
    need(savedBytes(song) == file, "repeat save bytes");
    same(original, material(*song), "repeat save");
    integrity(*song, true);
}
inline void saves(std::unique_ptr<Store>& song, const fs::path& folder, const Audio& heard) {
    const auto source = song->path();
    const auto uuid = song->projectUuid();
    const auto expected = material(*song, true);
    const auto pcm = samples(*song);
    roundTrip(song, heard);
    fs::create_directories(folder);
    const auto copyFile = folder / "copy.adi";
    const auto copied = song->saveCopy(copyFile);
    need(copied.ok && song->path() == source, "save copy", copied.error);
    {
        auto copy = openSong(copyFile);
        need(copy->projectUuid() != uuid && !History(*copy).canUndo(), "copy identity/history");
        same(expected, material(*copy, true), "copy");
        need(samples(*copy) == pcm, "copy sample bytes");
        roundTrip(copy, heard);
    }
    const auto asFile = folder / "renamed.adi";
    const auto saved = song->saveAs(asFile);
    need(saved.ok && song->path() == asFile && song->projectUuid() == uuid, "save as", saved.error);
    same(expected, material(*song, true), "save as");
    need(samples(*song) == pcm, "save as sample bytes");
    roundTrip(song, heard);
    need(song->close(), "close save as");
    song = openSong(source);
    same(expected, material(*song, true), "original after save as");
}
} // namespace day
