// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Schema 1.24: the fade system's stored part in a real project file.
//
// The clip volume curve, Auto Fades and authored fade shapes were written and
// tested over tables that a fixture installed by hand, while every real
// project lacked them and refused the edits. This file never installs a table.
// It takes a project as the program makes one, and a 1.23 song as that format
// made it, and proves for each: the three edits are accepted, they survive
// closing and opening the file, and Undo and Redo of each work after the
// reopen and are themselves saved.

#include "temp_directory.hpp"

#include "adi/auto_fades.hpp"
#include "adi/clip_fade_shapes.hpp"
#include "adi/clip_volume.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"

#include <SQLiteCpp/SQLiteCpp.h>

#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#ifndef ADI_SCHEMA_HISTORY_DIR
#error "ADI_SCHEMA_HISTORY_DIR must name docs/format/history"
#endif

namespace {

namespace fs = std::filesystem;
using namespace adi;

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  FAIL  %s\n", what.c_str());
    }
}
void section(const std::string& name) { std::printf("[%s]\n", name.c_str()); }

/// A 1.23 reader's gate names no fade marker. Since 1.30 every song also
/// carries org.adidaw.clip-warp/settings at minimum reader 1030, and since
/// 1.31 org.adidaw.track-routing/audio_io at 1031; those markers alone are
/// all such a reader may be told.
bool noFadeRefusal(const std::string& problem) {
    return problem.empty() ||
           problem == "Unsupported essential project extension org.adidaw.clip-warp/settings (minimum reader 1.30)" ||
           problem == "Unsupported essential project extension org.adidaw.clip-warp/settings (minimum reader 1.30), "
                      "org.adidaw.track-routing/audio_io (minimum reader 1.31)";
}

constexpr std::int64_t kQuarter = 5765760;
constexpr std::int64_t kTrack = 11;
constexpr std::int64_t kClip = 21;

/// Two audio tracks and two audio clips over one source, as plain rows: what a
/// song holds before any fade edit. The same rows go into both kinds of file.
void seedSong(SQLite::Database& db) {
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(11,'audio','Voice'),(12,'audio','Guitar');"
            "INSERT INTO media_files(id,hash_blake3,orig_name,sample_rate,channels,frames) "
            "VALUES(70,'fade-format-source','voice.wav',48000,1,96000);"
            "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) "
            "VALUES(21,11,'audio','Verse',0,5765760),(22,12,'audio','Riff',0,5765760);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) "
            "VALUES(21,70,0,48000),(22,70,48000,48000);");
}

/// A project as this build creates it.
fs::path newSong(const fs::path& dir) {
    const auto file = dir / "new-song.adi";
    StoreError error{};
    auto store = Store::create(file, error);
    if (!store) throw std::runtime_error(std::string("cannot create a project: ") + toString(error));
    seedSong(store->db());
    if (!store->close()) throw std::runtime_error("cannot close the new project");
    return file;
}

/// A song exactly as schema 1.23 created it, from that minor's frozen schema.
fs::path songAt23(const fs::path& dir) {
    const auto file = dir / "song-1-23.adi";
    std::ifstream in(fs::path(ADI_SCHEMA_HISTORY_DIR) / "schema-1.23.sql", std::ios::binary);
    const std::string ddl{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (ddl.empty()) throw std::runtime_error("cannot read the frozen 1.23 schema");
    SQLite::Database db(media::pathUtf8(file), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    db.exec("PRAGMA page_size = 4096");
    db.exec(ddl);
    db.exec("INSERT INTO project(id,name) VALUES(1,'Song from 1.23')");
    seedSong(db);
    return file;
}

struct Authored {
    clip_volume::Envelope curve{{500, -24, 0.8}, {24000, -3, -0.25}, {47500, 6}};
    engine::FadeShape shape{{0, 0, 0}, {0.2, 0.08, -0.9}, {0.4, 0.5, 0.5}, {0.8, 0.7, -0.25}, {1, 1, 0}};
    AutoFadeSettings song{true, false, true, 7.5, 12.0, AutoFadeLaw::EqualGain};
    AutoFadeSettings track{false, true, false, 3.0, 40.0, AutoFadeLaw::EqualPower};
};

struct State {
    clip_volume::Envelope curve;
    engine::FadeShapes shapes;
    AutoFadeSettings song;
    std::map<std::int64_t, AutoFadeSettings> tracks;
    int volumeMarkers = 0;
    int shapeMarkers = 0;
    bool operator==(const State&) const = default;
};

State stateOf(Store& store) {
    auto& db = store.db();
    const auto autoFades = readAutoFades(store);
    const auto marker = [&](const char* ns) {
        // The marker leaves min_reader at 0, so a reader that has the tables keeps editing the song.
        SQLite::Statement count(db, "SELECT count(*) FROM extensions WHERE ns=? AND criticality='essential' "
                                    "AND min_reader=0");
        count.bind(1, ns);
        return count.executeStep() ? count.getColumn(0).getInt() : -1;
    };
    return {clip_volume::read(store, kClip), clip_fade_shapes::read(db, kClip), autoFades.project, autoFades.tracks,
            marker("org.adidaw.clip-volume"), marker("org.adidaw.clip-fade-shapes")};
}

bool commit(Store& store, const OpRequest& request, const std::string& label, const std::string& what) {
    const auto result = OpJournal(store).commit(request);
    check(result.ok, label + ": " + what + (result.ok ? "" : " (" + result.error + ")"));
    return result.ok;
}

std::int64_t fadeInTicks(Store& store) {
    return store.db().execAndGet("SELECT fade_in_ticks FROM clips WHERE id=21").getInt64();
}

OpRequest fades(Payload payload) {
    OpRequest request;
    request.opType = "clip.setFades";
    request.payload = std::move(payload);
    return request;
}

std::unique_ptr<Store> openSong(const fs::path& file, const std::string& label, const std::string& what) {
    StoreError error{};
    auto store = Store::open(file, error);
    check(store != nullptr && error == StoreError::Ok,
          label + ": " + what + (store ? "" : std::string(" (") + toString(error) + ")"));
    return store;
}

void exercise(const fs::path& file, const std::string& label, std::optional<int> upgradedFrom) {
    section(label);
    const Authored authored;
    State saved;
    std::int64_t plainFade = 0;

    // --- first open: the three edits are accepted in a real file -----------------
    {
        auto store = openSong(file, label, "the file opens for writing");
        if (!store) return;
        auto& db = store->db();
        check(store->upgradedFromMinor() == upgradedFrom && store->schemaMinor() == kSchemaMinor &&
                  store->upgradeBackupPath().empty() == !upgradedFrom.has_value(),
              label + ": the open upgrades exactly when the file is older, and copies it first");
        check(db.tableExists("clip_volume_envelopes") && db.tableExists("clip_fade_shapes") &&
                  db.tableExists("auto_fade_settings"),
              label + ": the project has the three fade tables without a fixture installing them");
        check(stateOf(*store) == State{}, label + ": before any edit there is no curve, shape, setting or marker");

        if (!commit(*store, fades({{"id", kClip}, {"in", {{"ticks", kQuarter / 2}, {"startTicks", kQuarter / 8}}},
                                   {"out", {{"ticks", kQuarter / 8}}}}),
                    label, "plain fades are set"))
            return;
        plainFade = fadeInTicks(*store);
        const bool shape = commit(*store, fades({{"id", kClip}, {"in", {{"shape", clip_fade_shapes::payload(authored.shape)}}}}),
                                  label, "an authored fade shape is accepted");
        const bool curve = commit(*store, clip_volume::set(kClip, authored.curve), label, "a clip volume curve is accepted");
        const bool song = commit(*store, setAutoFades(std::nullopt, authored.song), label, "the song's Auto Fades are accepted");
        const bool track = commit(*store, setAutoFades(kTrack, authored.track), label, "a track's Auto Fades are accepted");
        if (!shape || !curve || !song || !track) return;

        saved = stateOf(*store);
        check(saved.curve == authored.curve && saved.shapes[0] == authored.shape && saved.shapes[1].empty() &&
                  saved.song == authored.song && saved.tracks.size() == 1 && saved.tracks.at(kTrack) == authored.track,
              label + ": each edit reads back as written");
        check(saved.volumeMarkers == 1 && saved.shapeMarkers == 1 && store->essentialExtensionProblem().empty() &&
                  noFadeRefusal(store->essentialExtensionProblem(kFadeSchemaUserVersion - 1)),
              label + ": the curve and the shape each write a marker that names no minimum reader; "
                      "a 1.23 reader that has the tables finds no fade marker to refuse");
        check(store->close(), label + ": the file closes");
    }

    // --- second open: everything survived; Undo and Redo of each ------------------
    {
        auto store = openSong(file, label, "the file opens again");
        if (!store) return;
        check(!store->upgradedFromMinor().has_value() && store->upgradeBackupPath().empty(),
              label + ": the second open upgrades nothing and copies nothing");
        const auto reopened = stateOf(*store);
        check(reopened.curve == saved.curve, label + ": the clip volume curve survives save and reopen");
        check(reopened.shapes == saved.shapes, label + ": the authored fade shape survives save and reopen");
        check(reopened.song == saved.song && reopened.tracks == saved.tracks,
              label + ": the Auto Fades settings of the song and the track survive save and reopen");
        check(reopened == saved, label + ": the markers survive with them");

        History history(*store);
        const auto undo = [&](const std::string& what) {
            const auto result = history.undo();
            check(result.ok, label + ": Undo after reopen, " + what + (result.ok ? "" : " (" + result.error + ")"));
        };
        const auto redo = [&](const std::string& what) {
            const auto result = history.redo();
            check(result.ok, label + ": Redo after reopen, " + what + (result.ok ? "" : " (" + result.error + ")"));
        };

        undo("the track's Auto Fades");
        auto now = stateOf(*store);
        check(now.tracks.empty() && now.song == saved.song && now.curve == saved.curve && now.shapes == saved.shapes,
              label + ": Undo removes only the track's Auto Fades");
        undo("the song's Auto Fades");
        now = stateOf(*store);
        check(now.song == AutoFadeSettings{} && !now.song.enabled() && now.curve == saved.curve &&
                  now.shapes == saved.shapes,
              label + ": Undo returns the song's Auto Fades to off");
        undo("the clip volume curve");
        now = stateOf(*store);
        check(now.curve.empty() && now.volumeMarkers == 0 && now.shapes == saved.shapes && now.shapeMarkers == 1,
              label + ": Undo removes the curve and its marker, and leaves the shape");
        undo("the authored fade shape");
        now = stateOf(*store);
        check(now.shapes[0].empty() && now.shapes[1].empty() && now.shapeMarkers == 0 &&
                  noFadeRefusal(store->essentialExtensionProblem(kFadeSchemaUserVersion - 1)),
              label + ": Undo removes the shape; no fade marker is left that a 1.23 reader must refuse");
        check(plainFade > 0 && fadeInTicks(*store) == plainFade,
              label + ": the plain fade under the shape keeps its length");

        redo("the authored fade shape");
        check(stateOf(*store).shapes == saved.shapes && stateOf(*store).shapeMarkers == 1,
              label + ": Redo restores the shape and its marker");
        redo("the clip volume curve");
        check(stateOf(*store).curve == saved.curve && stateOf(*store).volumeMarkers == 1,
              label + ": Redo restores the curve and its marker");
        redo("the song's Auto Fades");
        check(stateOf(*store).song == saved.song, label + ": Redo restores the song's Auto Fades");
        redo("the track's Auto Fades");
        check(stateOf(*store) == saved, label + ": after Redo of all four the file is as it was saved");
        check(!history.canRedo(), label + ": nothing is left to redo");
        check(store->close(), label + ": the file closes after Undo and Redo");
    }

    // --- third open: the Redo was saved; undo all and save that too ---------------
    {
        auto store = openSong(file, label, "the file opens a third time");
        if (!store) return;
        check(stateOf(*store) == saved, label + ": what Redo restored is in the file");
        History history(*store);
        bool undone = true;
        for (int step = 0; step < 4; ++step)
            undone = history.undo().ok && undone;
        check(undone && stateOf(*store) == State{}, label + ": all four undone again");
        check(store->close(), label + ": the file closes with the edits undone");
    }
    {
        auto store = openSong(file, label, "the file opens a fourth time");
        if (!store) return;
        History history(*store);
        check(stateOf(*store) == State{} && history.canRedo(),
              label + ": the undone state is in the file, with its Redo steps");
    }
}

int runAll() {
    std::printf("adi_fade_format_tests -- schema 1.24, ADR-0272, ADR-0273\n\n");
    adi::test::TempDirectory temp("fade_format", "songs");
    exercise(newSong(temp.path()), "a new project", std::nullopt);
    exercise(songAt23(temp.path()), "a 1.23 song", 23);
    std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        return runAll();
    } catch (const std::exception& e) {
        std::printf("\nFAILED -- exception escaped: %s\n", e.what());
        return 1;
    }
}
