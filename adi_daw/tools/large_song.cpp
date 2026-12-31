// SPDX-License-Identifier: AGPL-3.0-or-later
// Opt-in, headless document benchmark. See docs/BENCHMARKS.md.
#include "adi/audio/wav_file.hpp"
#include "adi/edit_plan.hpp"
#include "adi/media/blake3.hpp"
#include "adi/project_backup.hpp"
#include "adi/textproj.hpp"
#include "adi/ui/project_document.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#if defined(__linux__) || defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {
using namespace adi;
namespace fs = std::filesystem;
using Number = std::int64_t;
constexpr auto beat = textproj::kPPQ;
constexpr Number day = 86400000000;
constexpr Number epoch = 1735689600000000; // 2025-01-01 UTC

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
struct Size {
    int tracks = 200, clips = 5000, notes = 200000, points = 100000, samples = 2000;
    int seconds = 10800, edits = 1800, paste = 500, seed = 42;
    Number end() const { return seconds * 2 * beat; }
};
Size parse(int argc, char** argv) {
    Size s;
    const std::map<std::string_view, int*> options{
        {"--tracks",&s.tracks}, {"--clips",&s.clips}, {"--notes",&s.notes}, {"--points",&s.points},
        {"--samples",&s.samples}, {"--seconds",&s.seconds}, {"--edits",&s.edits},
        {"--paste",&s.paste}, {"--seed",&s.seed}};
    for (int i = 2; i < argc; i += 2) {
        const auto it = options.find(argv[i]);
        require(it != options.end() && i + 1 < argc, "expected --option number");
        const std::string_view arg(argv[i+1]);
        const auto* const end = arg.data() + arg.size();
        const auto result = std::from_chars(arg.data(), end, *it->second);
        require(result.ec == std::errc{} && result.ptr == end && *it->second > 0, "expected positive integer");
    }
    require(s.tracks >= 2 && s.tracks <= s.clips && s.clips <= 1000000 && s.samples < s.clips &&
            s.paste <= s.clips && s.seconds <= 86400 && s.edits <= 1990,
            "need 2 <= tracks <= clips <= 1000000, samples < clips, paste <= clips, seconds <= 86400, edits <= 1990");
    return s;
}
Number peakKiB() {
#if defined(__linux__) || defined(__APPLE__)
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
#if defined(__APPLE__)
        return usage.ru_maxrss / 1024;
#else
        return usage.ru_maxrss;
#endif
    }
#endif
    return -1;
}

// Aggregate statement executions and SQLite work on the document connection.
// Optional per-query details expose repeated scans even on a busy host.
struct Work {
    Number runs = 0, scans = 0, steps = 0;
    void add(sqlite3_stmt* stmt) {
        ++runs;
        scans += sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_FULLSCAN_STEP, 1);
        steps += sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_VM_STEP, 1);
    }
};
struct Trace {
    std::map<std::string, Work, std::less<>> queries;
    static int profile(unsigned, void* context, void* raw, void*) noexcept {
        auto* statement = static_cast<sqlite3_stmt*>(raw);
        auto& self = *static_cast<Trace*>(context);
        if (const auto* sql = sqlite3_sql(statement)) {
            try { self.queries[sql].add(statement); }
            catch (...) { self.failed = true; }
        }
        return 0;
    }
    bool failed = false;
    Work total() const {
        Work sum;
        for (const auto& [sql, w] : queries) {
            sum.runs += w.runs;
            sum.scans += w.scans;
            sum.steps += w.steps;
            if (w.scans >= 10000 || w.steps >= 1000000)
                std::cerr << w.runs << " calls " << w.scans << " scan " << w.steps << " vm " << sql.substr(0,150) << '\n';
        }
        return sum;
    }
};

template<class F>
void measure(const char* name, F f, Store* store = nullptr) {
    Trace trace;
    auto* db = store ? store->db().getHandle() : nullptr;
    if (db) sqlite3_trace_v2(db, SQLITE_TRACE_PROFILE, Trace::profile, &trace);
    const auto start = std::chrono::steady_clock::now();
    try { f(); }
    catch (...) {
        if (db) sqlite3_trace_v2(db, 0, nullptr, nullptr);
        throw;
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    if (db) sqlite3_trace_v2(db, 0, nullptr, nullptr);
    require(!trace.failed, "SQL trace failed");
    std::cerr << name << '\n';
    const auto w = trace.total();
    std::cout << name << ',' << std::chrono::duration<double,std::milli>(elapsed).count()
              << ',' << peakKiB() << ',';
    if (db) std::cout << w.runs << ',' << w.scans << ',' << w.steps;
    else std::cout << ",,";
    std::cout << std::endl;
}

OpRequest renameTrack(int index) {
    OpRequest op;
    op.opType = "track.rename";
    op.payload = {{"id",1},{"name","Part " + std::to_string(index)}};
    return op;
}

void sample(SQLite::Database& db, const fs::path& dir, int id, std::mt19937& rng) {
    const auto file = std::to_string(id) + ".wav";
    const auto path = dir / file;
    std::array<float,4800> pcm{};
    const double frequency = 220.0 + static_cast<double>(rng() % 440);
    for (std::size_t i = 0; i < pcm.size(); ++i)
        pcm[i] = static_cast<float>(0.005 * std::sin(6.283185307 * frequency * static_cast<double>(i) / 48000.));
    pcm.back() = static_cast<float>(id) / 10000000.f; // distinct content even at the same pitch
    audio::WavWriter writer(path,48000,1,audio::WavFormat::Float32);
    writer.write(pcm.data(),4800);
    writer.close();
    const auto hash = media::blake3File(path);
    require(bool(hash), "sample hash");
    SQLite::Statement row(db,"INSERT INTO media_files(id,hash_blake3,orig_name,rel_path,format,sample_rate,channels,frames)"
                             " VALUES(?,?,?,?,'wav',48000,1,4800)");
    row.bind(1,id); row.bind(2,hash.hex); row.bind(3,file); row.bind(4,file);
    row.exec();
}

// Split an integer total exactly, putting the remainder on the first rows.
int share(int total, int count, int index) { return total / count + (index < total % count ? 1 : 0); }

void makeMusic(Store& store, const fs::path& dir, const Size& s) {
    auto& db = store.db();
    SQLite::Transaction transaction(db);
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
            "INSERT INTO time_signature_map(pos_ticks,numerator,denominator) VALUES(0,4,4)");
    db.exec("UPDATE project SET sample_rate=48000,length_ticks=" + std::to_string(s.end()));
    std::mt19937 rng(static_cast<unsigned>(s.seed));
    const int midiClips = s.clips - s.samples;
    const int audioTracks = std::clamp(static_cast<int>(Number{s.tracks} * s.samples / s.clips),
                                       std::max(1,s.tracks-midiClips), std::min(s.samples,s.tracks-1));
    int clip = 0;
    for (int i = 0; i < s.tracks; ++i) {
        const bool audioTrack = i < audioTracks;
        const auto* kind = audioTrack ? "audio" : "midi";
        SQLite::Statement track(db,"INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(?,?,?,?)");
        track.bind(1,i+1); track.bind(2,kind); track.bind(3,"Track " + std::to_string(i+1));
        track.bind(4,i); track.exec();
        SQLite::Statement lane(db,"INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(?,'track',?,'pan')");
        lane.bind(1,i+1); lane.bind(2,i+1); lane.exec();
        std::vector<AutomationPoint> points;
        const int count = share(s.points,s.tracks,i);
        const double step = static_cast<double>(s.end()) / std::max(1,count);
        for (int j = 0; j < count; ++j) {
            AutomationPoint p{};
            p.point_id = static_cast<std::uint64_t>(j+1);
            p.time = static_cast<Number>(step * j);
            p.value = static_cast<double>(rng() % 1000) / 1000.;
            points.push_back(p);
        }
        if (count) require(store.putAutomationData(i+1,{},writeStream<AutomationPoint>(FourCC::Automation,points)), "pan");
        const int parts = audioTrack ? share(s.samples,audioTracks,i) : share(midiClips,s.tracks-audioTracks,i-audioTracks);
        const auto span = s.end() / parts;
        require(span >= beat/5, "too many clips for this duration");
        for (int part = 0; part < parts; ++part) {
            ++clip;
            const Number length = audioTrack ? beat/5 : (part+1 == parts ? s.end()-span*part : span);
            SQLite::Statement row(db,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(?,?,?,?,?)");
            row.bind(1,clip); row.bind(2,i+1); row.bind(3,kind); row.bind(4,part*span); row.bind(5,length);
            row.exec();
            if (audioTrack) {
                sample(db,dir,clip,rng);
                SQLite::Statement source(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(?,?,4800)");
                source.bind(1,clip); source.bind(2,clip); source.exec();
            } else {
                const int notes = share(s.notes,midiClips,clip-s.samples-1);
                const auto stride = length / std::max(1,notes);
                require(stride >= 2, "too many notes for this duration");
                std::vector<NoteRecord> records;
                for (int j = 0; j < notes; ++j) {
                    NoteRecord n{};
                    n.note_id = static_cast<std::uint64_t>(j+1);
                    n.start_ticks = j*stride; n.dur_ticks = stride/2;
                    n.key = static_cast<std::uint8_t>(36 + rng() % 48);
                    n.vel_on = 100; n.probability = 10000;
                    records.push_back(n);
                }
                require(store.putEventStream(clip,"notes",writeStream<NoteRecord>(FourCC::Notes,records)), "notes");
            }
        }
    }
    db.exec("INSERT INTO tracks(kind,name,index_in_parent) VALUES('master','Main'," + std::to_string(s.tracks) + ");"
            "INSERT INTO mixer_strip(track_id) SELECT id FROM tracks");
    transaction.commit();
}

Number databaseBytes(Store& store) {
    return store.db().execAndGet("SELECT page_count * page_size FROM pragma_page_count, pragma_page_size").getInt64();
}

void fixture(const fs::path& dir, const Size& size) {
    StoreError error{};
    auto store = Store::create(dir / "song.adi",error);
    require(bool(store),toString(error));
    makeMusic(*store,dir,size);
    const auto bytes = databaseBytes(*store);
    measure("history",[&] {
        OpJournal journal(*store);
        for (int i = 1; i <= size.edits; ++i) {
            const auto result = journal.commit(renameTrack(i));
            require(result.ok,result.error);
            require(result.retentionWarning.empty(),result.retentionWarning);
        }
    },store.get());
    // Date the real reversible edits across one year without changing the app clock.
    SQLite::Statement date(store->db(),"UPDATE ops SET ts_utc=?+(seq-1)*? WHERE op_type='track.rename'");
    date.bind(1,epoch);
    date.bind(2,365*day/std::max(1,size.edits-1));
    require(date.exec() == size.edits,"history size");
    std::cerr << "history growth (database pages, bytes) " << databaseBytes(*store)-bytes << '\n';
}

void exercise(const fs::path& dir, const Size& size) {
    fs::copy_file(dir/"song.adi",dir/"working.adi");
    std::unique_ptr<ui::ProjectDocument> doc;
    measure("open",[&] {
        std::string error;
        doc = ui::ProjectDocument::open(dir/"working.adi",false,{},error);
        require(bool(doc),error);
    });
    auto& store = doc->store();
    measure("first_sound",[&] {
        doc->prepare(48000,256);
        auto& session = doc->session();
        session.transport().play();
        require(session.clips() && session.clips()->prime(std::chrono::seconds(60)), "prime");
        std::array<float,512> samples{};
        float* channels[]{samples.data(),samples.data()+256};
        for (int i = 0; i < 16; ++i) {
            doc->process({channels,nullptr,2,0,256,0});
            if (std::any_of(samples.begin(),samples.end(),[](float x) { return std::abs(x) > 1.e-8f; })) {
                session.transport().play(false);
                return;
            }
        }
        throw std::runtime_error("silent playback");
    },&store);
    measure("save",[&] {
        const auto result = doc->takeSnapshot("Saved",epoch+366*day,0);
        require(result.ok,result.error);
    },&store);
    measure("backup",[&] {
        backup::Job job;
        const auto prepared = backup::prepare(store,epoch+367*day,job);
        require(prepared.ok,prepared.error);
        const auto result = backup::write(job);
        require(result.file.ok,result.file.error);
    },&store);
    const auto sync = [&](const ui::SubmitResult& result) {
        require(result.ok,result.error);
        require(doc->synchronise(),doc->error());
    };
    const auto name = [&] { return store.db().execAndGet("SELECT name FROM tracks WHERE id=1").getString(); };
    const auto before = name();
    measure("edit",[&] { sync(doc->ops().submit(renameTrack(0))); },&store);
    require(name() != before,"rename");
    measure("undo",[&] {
        const auto result = doc->ops().undo();
        require(result.ok,result.error);
        require(doc->synchronise(),doc->error());
    },&store);
    require(name() == before,"undo did not restore name");
    // Avoid charging the preservation of an abandoned Redo branch to tempo insertion.
    measure("redo",[&] {
        const auto result = doc->ops().redo();
        require(result.ok,result.error);
        require(doc->synchronise(),doc->error());
    },&store);
    measure("tempo",[&] {
        OpRequest tempo;
        tempo.opType = "project.insertTempoEvent";
        tempo.payload = {{"pos",size.end()/2},{"bpm",126.0}};
        sync(doc->ops().submit(std::move(tempo)));
    },&store);
    {
        clip_edit::RangeSelection selection{{},{0,0},{0,size.end()}};
        std::vector<Number> picked;
        // Pick a mix of audio and MIDI in chronological order.
        SQLite::Statement rows(store.db(),"SELECT id,track_id FROM clips ORDER BY pos_ticks,id LIMIT ?");
        rows.bind(1,size.paste);
        while (rows.executeStep()) {
            picked.push_back(rows.getColumn(0).getInt64());
            selection.tracks.push_back(rows.getColumn(1).getInt64());
        }
        std::ranges::sort(selection.tracks);
        auto end = std::unique(selection.tracks.begin(),selection.tracks.end());
        selection.tracks.erase(end,selection.tracks.end());
        const edit_plan::Options options{};
        clip_edit::RangeCopy copy;
        measure("copy",[&] {
            copy = clip_edit::copySelectedClips(store,selection,picked,options);
            require(copy.ok,copy.error);
        },&store);
        measure("paste",[&] {
            auto edit = clip_edit::preparePasteRange(store,copy,selection.tracks,{0,size.end()},options);
            require(edit.ok,edit.error);
            sync(doc->ops().commitPrepared(std::move(edit),
                [](Store& target, clip_edit::PreparedEdit& captured, Actor actor) {
                    return clip_edit::commitPrepared(target,captured,actor);
                }));
        },&store);
        require(store.db().execAndGet("SELECT count(*) FROM clips").getInt() == size.clips+size.paste,"paste size");
    }
    measure("save_as",[&] {
        require(doc->saveAs(dir/"saved.adi"),doc->error());
        require(doc->warning().empty(),doc->warning());
    });
    measure("close",[&] { doc.reset(); });
}
} // namespace

int main(int argc, char** argv) {
    try {
        require(argc >= 2,"usage: adi_large_song NEW_DIRECTORY [--tracks N --clips N --notes N --points N "
                          "--samples N --seconds N --edits N --paste N --seed N]");
        const auto size = parse(argc,argv);
        const auto dir = fs::absolute(argv[1]);
        require(fs::create_directory(dir),"output directory already exists");
        std::cout << "phase,ms,peak_KiB,statements,fullscan_steps,vm_steps\n";
        fixture(dir,size);
        exercise(dir,size);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "large song: " << e.what() << '\n';
        return 1;
    }
}
