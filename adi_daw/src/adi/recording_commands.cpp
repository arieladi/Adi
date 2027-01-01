// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/recording_commands.hpp"
#include "adi/controller_lanes.hpp"
#include "adi/engine/audio_memory.hpp"
#include "adi/audio/decode.hpp"
#include "adi/engine/recording_recovery_plan.hpp"
#include "adi/engine/recording_recovery_wave.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/engine/timeline_clip_sql.hpp"
#include "adi/engine/warp_projection.hpp"
#include "adi/textproj.hpp"
#include "adi/engine/clip_details.hpp"
#include "adi/engine/timeline_clip_sql.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/media/published_rollback.hpp"
#include "adi/render/queue.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "adi/clip_image.hpp"
#include "adi/edit_plan.hpp"
#include "adi/edit_rows.hpp"
#include "adi/edit_time.hpp"
#include "adi/freeze_groups.hpp"
#include "adi/note_stream_detail.hpp"
#include "adi/row_capture.hpp"
#include "adi/smooth_comp_edges.hpp"
#include "adi/take_lane_ops.hpp"
#include <algorithm>
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <utf8proc.h>
#include <charconv>
#include <cmath>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iterator>
#include <map>
#include <set>
#include <limits>
#include <stdexcept>
#include <utility>
namespace adi::recording {
namespace fs=std::filesystem;
namespace {
using FileStamp = media::FileRevision;

FileStamp fileStamp(const fs::path& path) {
    std::error_code error;
    const auto revision = media::readFileRevision(path, error);
    if (!revision) throw std::runtime_error("cannot inspect recording media: " + error.message());
    return *revision;
}

fs::path recordingFolder(const fs::path& projectFolder) {
    return projectFolder / "Samples" / "Recorded";
}

void requireRecordingFolder(const fs::path& folder) {
    if (fs::is_symlink(fs::symlink_status(folder.parent_path())) || fs::is_symlink(fs::symlink_status(folder)))
        throw std::runtime_error("recording audio directories must not be symlinks");
}
}

struct StagedTake::Data {
    struct Wave {
        fs::path source, staged;
        FileStamp sourceProof, stageProof;
        std::string hash;
        int bits;
    };
    engine::AudioRecordingResult recorded;
    fs::path folder, publicationDirectory;
    std::vector<Wave> waves;
    ~Data() {
        if (!publicationDirectory.empty()) {
            std::error_code ignored;
            fs::remove_all(publicationDirectory, ignored);
        }
    }
};

struct RecordingEdit::Files {
    struct Asset {
        fs::path source,staged,target;
        std::string hash;
        std::optional<FileStamp> sourceProof{}, stageProof{}, publishedProof{};
        std::int64_t mediaId = 0;
        std::optional<Payload> previousMedia{};
        bool reusedOwned = false;
    };
    std::vector<Asset> assets;
    engine::AudioRecordingResult source;
    std::string midiRecordingId, midiProjectUuid;
    fs::path midiDirectory;
    std::shared_ptr<media::ProjectFileLease> midiOwnership;
    bool midiRecovered = false;
    bool midiOnlyReceipt = false;
    fs::path publicationDirectory;
    std::shared_ptr<const StagedTake::Data> stagedTake;
    std::shared_ptr<media::detail::PublishedRollback> publications;
    ~Files(){if(!publicationDirectory.empty()){std::error_code ignored;fs::remove_all(publicationDirectory,ignored);}}
    bool committed=false,keepPrivate=false;
    bool slotPlacement = false;
};
struct RecordingEdit::PreparedSource {
    std::int64_t mediaId;
    std::optional<OpRequest> mediaEdit;
    std::string trackName;
};
namespace {
std::string identity(Store& store) {
    SQLite::Statement query(store.db(),"PRAGMA database_list");
    while(query.executeStep())if(query.getColumn(1).getString()=="main")return query.getColumn(2).getString();
    throw std::runtime_error("recording needs a project connection");
}
// One file can have several spellings: a short folder name, a mapped drive, a link.
bool sameProjectFile(const std::string& planned,const std::string& opened) {
    if(planned==opened)return true;
    std::error_code ignored;
    const auto first=media::readFileIdentity(media::pathFromUtf8(planned),ignored);
    return first && first==media::readFileIdentity(media::pathFromUtf8(opened),ignored);
}
std::string projectUuid(const SQLite::Database& db) {
    SQLite::Statement query(db,"SELECT value FROM adi_meta WHERE key='project_uuid'");
    return query.executeStep()?query.getColumn(0).getString():std::string{};
}
std::string receiptKey(const std::string& id) {
    return "recording.placed."+id;
}
std::string midiReceiptKey(const std::string& id) {
    return "recording.placed."+id+".midi";
}
bool hasReceipt(const SQLite::Database& db,const std::string& id) {
    SQLite::Statement query(db,"SELECT 1 FROM adi_meta WHERE key=?");
    query.bind(1,receiptKey(id));
    return query.executeStep();
}
bool hasMidiReceipt(const SQLite::Database& db,const std::string& id) {
    SQLite::Statement query(db,"SELECT 1 FROM adi_meta WHERE key=?");
    query.bind(1,midiReceiptKey(id));
    return query.executeStep();
}
struct Read {
    std::optional<SQLite::Transaction> transaction;
    explicit Read(SQLite::Database& db){if(sqlite3_get_autocommit(db.getHandle())!=0)transaction.emplace(db,SQLite::TransactionBehavior::DEFERRED);}
};
// Check the entire take on one snapshot before staging any files. Frozen group
// members keep their own frozen flag clear, so read the stored membership too.
void checkRecordingDestinations(SQLite::Database& db,const engine::recording_recovery::TakePlan& plan,
                                bool checkMidi = true) {
    Read snapshot(db);
    std::set<std::int64_t> frozen;
    for(const auto& [root,members]:freeze::groups(db)) {
        frozen.insert(root);
        for(const auto& member:members)frozen.insert(member.id);
    }
    SQLite::Statement track(db,"SELECT kind FROM tracks WHERE id=? AND locked=0 AND frozen=0");
    const auto require=[&](std::int64_t id,bool midi) {
        track.reset();
        track.bind(1,id);
        if(!frozen.contains(id) && track.executeStep()) {
            const auto kind=track.getColumn(0).getString();
            if(midi ? (kind=="midi" || kind=="instrument") : kind=="audio")return;
        }
        throw std::runtime_error("recording track "+std::to_string(id)+" no longer accepts a take");
    };
    for(const auto& target:plan.targets)require(target.trackId,false);
    if(checkMidi && plan.midi)for(const auto& target:plan.midi->tracks)require(target.trackId,true);
}
std::string recordingStem(std::string name) {
    // Leave room before the 200-byte portable limit for a device-name prefix,
    // a space, all digits of a uint64_t ordinal, and ".wav".
    constexpr std::size_t maxStemBytes = 174;
    if (name.size() > maxStemBytes) {
        auto end = maxStemBytes;
        while (end > 0 && (static_cast<unsigned char>(name[end]) & 0xc0U) == 0x80U)
            --end;
        name.resize(end);
    }
    render::NameContext context;
    context.track = std::move(name);
    try {
        return render::resolveName("{track}", context);
    } catch (const std::invalid_argument &) {
        return "Recording";
    }
}
std::string foldedRecordingName(const std::string &name) {
    utf8proc_uint8_t *data = nullptr;
    const auto flags = static_cast<utf8proc_option_t>(UTF8PROC_STABLE | UTF8PROC_COMPOSE | UTF8PROC_CASEFOLD);
    const auto size = utf8proc_map(reinterpret_cast<const utf8proc_uint8_t *>(name.data()),
                                  static_cast<utf8proc_ssize_t>(name.size()), &data, flags);
    const std::unique_ptr<utf8proc_uint8_t, decltype(&std::free)> owned(data, &std::free);
    if (size < 0)
        return name; // an unrelated directory entry may have an opaque, non-UTF-8 name
    return {reinterpret_cast<const char *>(data), static_cast<std::size_t>(size)};
}
class RecordingFileNames {
    const fs::path &folder_;
    std::map<std::string, std::uint64_t> last_;
public:
    explicit RecordingFileNames(const fs::path &folder) : folder_(folder) {
        for (const auto &entry : fs::directory_iterator(folder_)) {
            const auto name = foldedRecordingName(media::pathUtf8(entry.path().filename()));
            if (!name.ends_with(".wav"))
                continue;
            const auto separator = name.rfind(' ');
            if (separator == std::string::npos || name.size() - separator < 9)
                continue; // a space, at least four digits, and ".wav"
            std::uint64_t ordinal = 0;
            const auto *end = name.data() + name.size() - 4;
            const auto parsed = std::from_chars(name.data() + separator + 1, end, ordinal);
            if (parsed.ec == std::errc{} && parsed.ptr == end) {
                auto &last = last_[name.substr(0, separator)];
                last = std::max(last, ordinal);
            }
        }
    }
    fs::path next(const std::string &trackName) {
        const auto stem = recordingStem(trackName);
        auto &last = last_[foldedRecordingName(stem)];
        while (last < std::numeric_limits<std::uint64_t>::max()) {
            auto digits = std::to_string(++last);
            if (digits.size() < 4)
                digits.insert(0, 4 - digits.size(), '0');
            const auto path = folder_ / media::pathFromUtf8(stem + " " + digits + ".wav");
            // Catch native aliases and entries created after the directory scan.
            std::error_code error;
            const auto status = fs::symlink_status(path, error);
            if (error == std::errc::no_such_file_or_directory || (!error && status.type() == fs::file_type::not_found))
                return path;
            if (error)
                throw fs::filesystem_error("inspect recording destination", path, error);
        }
        throw std::runtime_error("recording file numbers are exhausted");
    }
};
bool recordingFileMatches(const fs::path &path, const std::string &hash) {
    if (!fs::is_regular_file(fs::symlink_status(path)))
        return false;
    const auto existing = media::blake3File(path);
    return existing && existing.hex == hash;
}
std::optional<std::pair<fs::path, FileStamp>> verifiedOwnedRecording(
    const fs::path &folder, const Payload &previous, std::stop_token stop) {
    if (previous.at("missing") != 0)
        return {};
    const auto project = folder.parent_path().parent_path();
    const auto owned = fs::weakly_canonical(folder);
    // Resolve in the same order as media::resolveMedia. Only verify a file
    // owned by this project, and honor cancellation during the full read.
    struct Candidate { fs::path path; std::string raw; bool mustBeOwnedBeforeStat = false; };
    std::vector<Candidate> candidates;
    if (!previous.at("rel_path").is_null()) {
        const auto relRaw = previous.at("rel_path").get<std::string>();
        const auto relative = media::pathFromUtf8(relRaw);
        if (media::isDevicePath(relRaw) || media::isDriveRelativePath(relRaw) ||
            media::isAbsolutePathText(relRaw, relative))
            return {};
        candidates.push_back({project / relative, relRaw, false});
    }
    const auto basename = media::pathFromUtf8(previous.at("orig_name").get<std::string>()).filename();
    const auto baseRaw = basename.empty() ? std::string{} : media::pathUtf8(basename);
    if (!basename.empty() && basename != "." && basename != ".." &&
        baseRaw.find_first_of("/\\") == std::string::npos) {
        const auto cand = project / "audio" / basename;
        candidates.push_back({cand, media::pathUtf8(cand), false});
    }
    if (!previous.at("abs_path_hint").is_null()) {
        const auto hintRaw = previous.at("abs_path_hint").get<std::string>();
        const auto hint = media::pathFromUtf8(hintRaw);
        if (media::isAbsolutePathText(hintRaw, hint))
            candidates.push_back({hint, hintRaw, true});
    }
    for (const auto &candidate : candidates) {
        std::string pathErr;
        if (!media::pathAllowedFromProject(project, candidate.path, candidate.raw, pathErr))
            return {};
        std::error_code error;
        if (candidate.mustBeOwnedBeforeStat) {
            const auto parent = fs::weakly_canonical(candidate.path.parent_path(), error);
            if (error || parent != owned) return {};
        }
        const bool exists = fs::exists(candidate.path, error);
        if (error) return {};
        if (!exists)
            continue;
        if (!candidate.mustBeOwnedBeforeStat &&
            (fs::weakly_canonical(candidate.path.parent_path(), error) != owned || error))
            return {};
        const auto proof = media::readFileRevision(candidate.path, error);
        if (!proof) return {};
        const auto actual = media::blake3File(candidate.path, stop);
        if (actual && actual.hex == previous.at("hash_blake3").get_ref<const std::string &>() &&
            media::readFileRevision(candidate.path, error) == proof)
            return std::pair{candidate.path, *proof};
        return {};
    }
    return {};
}
void bindPublishedRecording(std::vector<OpRequest> &requests, std::int64_t mediaId,
                            const fs::path &target, const fs::path &project, bool reusedOwned) {
    const auto request = std::find_if(requests.begin(), requests.end(), [&](const OpRequest &item) {
        return (item.opType == "media.import" || item.opType == "media.relink") && item.payload.at("id") == mediaId;
    });
    if (request == requests.end())
        throw std::runtime_error("recording media binding has no captured request");
    if (reusedOwned) {
        requests.erase(request);
        return;
    }
    const auto relative = media::pathUtf8(target.lexically_relative(project));
    if (request->opType == "media.import") {
        request->payload["row"]["rel_path"] = relative;
        request->payload["row"]["orig_name"] = media::pathUtf8(target.filename());
    } else {
        request->payload["paths"]["rel_path"] = relative;
    }
}
fs::path reservePublication(const fs::path& parent) {
    static std::atomic<std::uint64_t> serial{0};
    for(unsigned attempt=0;attempt<128;++attempt) {
        const auto path=parent/(".adi-media-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+"-"+std::to_string(serial.fetch_add(1)));
        std::error_code error;if(fs::create_directory(path,error))return path;
        if(error && error!=std::errc::file_exists)throw fs::filesystem_error("stage recording publication",path,error);
    }
    throw std::runtime_error("cannot reserve recording publication staging");
}
engine::TempoMap tempoOf(Store& store, bool addDefaultLeadIn = true) {
    std::vector<rows::TempoEvent> events;
    SQLite::Statement points(store.db(),"SELECT pos_ticks,bpm,curve,tension FROM tempo_map ORDER BY pos_ticks,id");
    while(points.executeStep()) {
        const auto at=points.getColumn(0).getInt64();const auto bpm=points.getColumn(1).getDouble();
        if(at<0 || !std::isfinite(bpm) || bpm<=0 || bpm>=1000)throw std::runtime_error("recording placement needs a valid tempo map");
        events.push_back({at,bpm,points.getColumn(2).getInt(),points.getColumn(3).getDouble()});
    }
    if(addDefaultLeadIn && !events.empty() && events.front().posTicks!=0)
        events.insert(events.begin(),{0,120,0,0});
    return engine::TempoMap::fromRows(events);
}
std::optional<std::int64_t> exactRecordingTick(const engine::TempoMap& tempo,std::int64_t sample,std::uint32_t rate) {
    if(sample<0 || sample>(std::int64_t{1}<<50))throw std::runtime_error("recording exceeds supported timeline sample precision");
    const auto tick=tempo.secondsToTicks(static_cast<double>(sample)/rate);
    const double replayed=tempo.ticksToSeconds(tick)*rate;
    if(!std::isfinite(replayed) || replayed<0 || replayed>0x1p50 || std::llround(replayed)!=sample)
        return std::nullopt;
    return tick;
}
std::int64_t tickAt(const engine::TempoMap& tempo,std::int64_t sample,std::uint32_t rate) {
    const auto tick=exactRecordingTick(tempo,sample,rate);
    if(!tick)throw std::runtime_error("recording boundary cannot preserve its sample on this musical clock");
    return *tick;
}
void validatePunchBoundary(const engine::TempoMap& tempo,const engine::RecordingPunchWindow::Boundary& boundary,
                           std::uint32_t rate) {
    const auto sample = static_cast<long double>(tempo.ticksToSeconds(boundary.tick)) * rate;
    if(!std::isfinite(sample) || sample < 0 || sample > 0x1p50L || std::llround(sample)!=boundary.sample)
        throw std::runtime_error("the recording clock changed at a punch boundary");
}

struct RecordedPiece {
    std::int64_t id=0,begin=0,end=0;
    std::uint64_t source=0;
    std::string name;
    std::optional<std::pair<std::int64_t,std::int64_t>> placementTicks{};
};
Payload binary(std::span<const std::byte> bytes) {
    std::vector<std::uint8_t> data;
    data.reserve(bytes.size());
    for (const auto byte : bytes)
        data.push_back(std::to_integer<std::uint8_t>(byte));
    return Payload::binary(std::move(data));
}

std::vector<std::byte> recordingWarpMap(const engine::TempoMap& tempo, std::int64_t firstTick,
                                         std::int64_t lastTick, std::int64_t frames, std::uint32_t rate) {
    if (frames > std::numeric_limits<std::int32_t>::max())
        return {}; // preserve long takes beyond the current Warp renderer's frame limit
    std::vector<WarpMarker> knots{{0, 0}};
    for (const auto& point : tempo.events) {
        if (point.posTicks <= firstTick || point.posTicks >= lastTick)
            continue;
        const auto tick = point.posTicks - firstTick;
        const auto source = engine::warpSourceSamples(tempo, firstTick, tick, rate);
        if (source > knots.back().sourceFrame && source < frames)
            knots.push_back({source, tick});
    }
    knots.push_back({frames, lastTick - firstTick});
    std::vector<WarpMarker> markers;
    const bool hasRamps = std::any_of(tempo.events.begin(), tempo.events.end(),
        [](const engine::TempoEvent& point) { return point.curve == 1 || point.curve == 2; });
    if (!hasRamps) {
        markers = std::move(knots);
    } else {
        const auto seconds = [&](std::int64_t ticks) {
            return ticks < 0 ? static_cast<double>(ticks) / textproj::kPPQ * 60.0 / tempo.bpmAt(0)
                             : tempo.ticksToSeconds(ticks);
        };
        const double originSeconds = seconds(firstTick);
        const auto exactFrame = [&](std::int64_t tick) {
            return (seconds(firstTick + tick) - originSeconds) * static_cast<double>(rate);
        };
        constexpr std::size_t kMaxMarkers = 1000000;
        markers.reserve(knots.size());
        markers.push_back(knots.front());
        const auto subdivide = [&](auto&& self, const WarpMarker& left, double leftFrame,
                                   const WarpMarker& right, double rightFrame) -> void {
            if (markers.size() < kMaxMarkers) {
                const auto source = left.sourceFrame + (right.sourceFrame - left.sourceFrame) / 2;
                if (source > left.sourceFrame && source < right.sourceFrame) {
                    const auto progress = static_cast<long double>(source - left.sourceFrame) /
                                          static_cast<long double>(right.sourceFrame - left.sourceFrame);
                    const auto tick = left.tick +
                                      std::llround(progress * static_cast<long double>(right.tick - left.tick));
                    if (tick > left.tick && tick < right.tick) {
                        const auto midFrame = exactFrame(tick);
                        if (std::isfinite(midFrame) && midFrame >= 0.0 && midFrame <= 0x1p50) {
                            const auto rounded = std::llround(midFrame);
                            if (rounded > left.sourceFrame && rounded < right.sourceFrame &&
                                std::abs(midFrame - std::lerp(leftFrame, rightFrame, static_cast<double>(progress))) > 0.25) {
                                const WarpMarker middle{rounded, tick};
                                self(self, left, leftFrame, middle, midFrame);
                                self(self, middle, midFrame, right, rightFrame);
                                return;
                            }
                        }
                    }
                }
            }
            if (markers.size() < kMaxMarkers) markers.push_back(right);
        };
        double previous = exactFrame(knots.front().tick);
        for (std::size_t i = 1; i < knots.size(); ++i) {
            const double next = exactFrame(knots[i].tick);
            subdivide(subdivide, knots[i - 1], previous, knots[i], next);
            previous = next;
        }
    }
    // Compensated placement is already sample-exact. Keep the original PCM if the
    // current clock cannot reproduce that exact interval through the Warp renderer.
    try {
        const auto projected = engine::projectWarpAnchors(markers, tempo, firstTick, rate);
        if (!std::all_of(projected.begin(), projected.end(), [](const auto& anchor) {
                return anchor.sourceFrame == anchor.outputFrame;
            }))
            return {};
    } catch (const std::runtime_error&) {
        return {};
    }
    auto encoded = audio::writeWarpMap(markers, static_cast<std::uint64_t>(frames));
    return std::move(encoded.bytes);
}

std::optional<std::int64_t> captureStartNanos(std::int64_t sample,std::uint32_t rate);
Payload recordedImage(Store& store,const engine::TempoMap& tempo,const RecordedPiece& piece,
    std::int64_t track,std::int64_t media,std::uint32_t rate,std::optional<std::int64_t> lane={}) {
    auto ticks=piece.placementTicks;
    std::optional<std::int64_t> firstTick,lastTick;
    if(!ticks) {
        firstTick=exactRecordingTick(tempo,piece.begin,rate);
        lastTick=exactRecordingTick(tempo,piece.end,rate);
        if(firstTick && lastTick && *firstTick<*lastTick)ticks=std::pair{*firstTick,*lastTick};
    }
    Payload cells={{"id",piece.id},{"track_id",track},{"kind","audio"},{"name",piece.name},
                   {"lane_id",lane?Payload(*lane):Payload{}}};
    if(ticks) {
        const auto [first,last]=*ticks;
        if(last<=first)throw std::runtime_error("recorded pass has no representable musical extent");
        cells.update({{"time_base",0},{"pos_ticks",first},{"length_ticks",last-first}});
    } else {
        // A corrected pass can meet a neighboring musical piece at one exact
        // sample even if its other boundary cannot be placed on the tick grid.
        const auto boundary=[&](std::int64_t sample,std::optional<std::int64_t> tick) {
            return tick?std::optional{edit::nanosFromSeconds(tempo.ticksToSeconds(*tick))}:captureStartNanos(sample,rate);
        };
        const auto first=boundary(piece.begin,firstTick),last=boundary(piece.end,lastTick);
        if(!first || !last || *last<=*first)throw std::runtime_error("recorded pass has no representable time extent");
        cells.update({{"time_base",1},{"pos_ns",*first},{"length_ns",*last-*first}});
    }
    auto row=edit::defaultRow(store.db(),"clips",cells);
    auto audio=edit::defaultRow(store.db(),"audio_clips",{{"clip_id",piece.id},{"media_id",media},
        {"src_start_frames",static_cast<std::int64_t>(piece.source)},{"src_len_frames",piece.end-piece.begin}});
    if(ticks) {
        const auto [first,last]=*ticks;
        if(const auto markers=recordingWarpMap(tempo,first,last,piece.end-piece.begin,rate);!markers.empty()) {
            audio["warp_enabled"]=1;
            audio["warp_mode"]="beats";
            audio["warp_markers"]=binary(markers);
        }
    }
    return {{"id",piece.id},{"row",std::move(row)},
        {"children",{{"audio_clips",Payload::array({std::move(audio)})}}},{"alias_links",Payload::array()}};
}

bool validExpressionValue(ExpressionDim dimension, float value) {
    if (!std::isfinite(value))
        return false;
    switch (dimension) {
    case ExpressionDim::Pitch: return value >= -48.0f && value <= 48.0f;
    case ExpressionDim::Pressure:
    case ExpressionDim::Timbre: return value >= 0.0f && value <= 1.0f;
    case ExpressionDim::Gain: return true;
    case ExpressionDim::Pan: return value >= -1.0f && value <= 1.0f;
    }
    return static_cast<unsigned>(dimension) >= 64;
}

Payload recordedMidiImage(Store& store, const MidiLinearTake& take, clip_edit::CopyIds& allocated, bool loop = false) {
    if (take.track <= 0 || take.clip <= 0 || take.start < 0 || take.length <= 0 ||
        take.start > std::numeric_limits<std::int64_t>::max() - take.length)
        throw std::runtime_error("invalid linear MIDI recording placement");
    SQLite::Statement track(store.db(), "SELECT kind,locked,frozen,name FROM tracks WHERE id=?");
    track.bind(1, take.track);
    if (!track.executeStep() || track.getColumn(1).getInt() != 0 || track.getColumn(2).getInt() != 0)
        throw std::runtime_error("MIDI recording target is missing, locked or frozen");
    const auto kind = track.getColumn(0).getString();
    if (kind != "midi" && kind != "instrument")
        throw std::runtime_error("MIDI recording needs a MIDI or instrument track");

    struct NoteExtent { std::int64_t duration; bool expressed = false; };
    std::map<std::uint64_t, NoteExtent> extents;
    for (const auto& note : take.notes) {
        // A loop pass keeps a key held across the loop end at its whole length (SC-565).
        if (note.start < 0 || note.start >= take.length || note.duration <= 0 ||
            note.duration > (loop ? (std::int64_t{1} << 50) - take.start : take.length) - note.start)
            throw std::runtime_error("MIDI recorded note lies outside the take");
        if (note.id == 0 || !extents.emplace(note.id, NoteExtent{note.duration}).second)
            throw std::runtime_error("MIDI recorded notes need distinct assigned identities");
    }

    Payload children = Payload::object();
    std::set<std::pair<std::uint64_t, ExpressionDim>> lanes;
    for (const auto& lane : take.expression) {
        const auto note = extents.find(lane.noteId);
        if (note == extents.end() || lane.points.empty() ||
            lane.points.size() > StreamReader<ExpressionPoint>::kMaxRecordsAtOnce ||
            !lanes.emplace(lane.noteId, lane.dimension).second)
            throw std::runtime_error("invalid MIDI recorded expression lane");
        std::int64_t previous = -1;
        for (const auto& point : lane.points) {
            if (point.time_ticks <= previous || point.time_ticks > note->second.duration ||
                !validExpressionValue(lane.dimension, point.value) || !std::isfinite(point.tension) ||
                point.curve > static_cast<std::uint8_t>(Curve::Bezier) ||
                std::any_of(std::begin(point.reserved), std::end(point.reserved), [](auto value) { return value != 0; }))
                throw std::runtime_error("invalid MIDI recorded expression point");
            previous = point.time_ticks;
        }
        note->second.expressed = true;
        if (!children.contains("note_expression"))
            children["note_expression"] = Payload::array();
        children["note_expression"].push_back(edit::defaultRow(store.db(), "note_expression", {
            {"id", allocated.next("note_expression")}, {"clip_id", take.clip},
            {"note_id", static_cast<std::int64_t>(lane.noteId)}, {"dimension", static_cast<int>(lane.dimension)},
            {"data", binary(writeStream<ExpressionPoint>(FourCC::Expression, lane.points))},
        }));
    }

    if (!take.notes.empty()) {
        notes::Diff diff;
        diff.added.reserve(take.notes.size());
        for (auto note : take.notes) {
            note.flags &= ~static_cast<std::uint32_t>(NoteFlags::HasExpression);
            if (extents.at(note.id).expressed)
                note.flags |= NoteFlags::HasExpression;
            std::string error;
            auto record = notes::makeRecord(note, {}, error);
            if (!record)
                throw std::runtime_error(error);
            diff.added.push_back(std::move(*record));
        }
        auto plan = notes::detail::planRecords(notes::detail::emptyNotes(), diff);
        if (!plan.ok || !plan.changed)
            throw std::runtime_error(plan.error);
        children["event_streams"] = Payload::array({edit::defaultRow(store.db(), "event_streams", {
            {"id", allocated.next("event_streams")}, {"clip_id", take.clip},
            {"stream_kind", "notes"}, {"data", binary(plan.bytes)},
        })});
    }

    std::set<std::pair<int, int>> controllerAddresses;
    for (const auto& lane : take.controllers) {
        if (lane.channel < 0 || lane.channel >= 16 || !controllers::validController(lane.controller) ||
            lane.points.empty() || lane.points.size() > StreamReader<AutomationPoint>::kMaxRecordsAtOnce ||
            !controllerAddresses.emplace(lane.channel, lane.controller).second)
            throw std::runtime_error("invalid recorded MIDI controller lane");
        std::vector<AutomationPoint> points;
        std::set<std::uint64_t> pointIds;
        points.reserve(lane.points.size());
        std::int64_t previous = -1;
        for (const auto& point : lane.points) {
            if (!point.id || !pointIds.insert(point.id).second || point.timeTicks < 0 ||
                point.timeTicks < previous || point.timeTicks >= take.length || !std::isfinite(point.value) ||
                point.value < 0. || point.value > 1. || !std::isfinite(point.tension) ||
                point.tension < -1.f || point.tension > 1.f || point.curve > static_cast<std::uint8_t>(Curve::Bezier))
                throw std::runtime_error("invalid recorded MIDI controller point");
            previous = point.timeTicks;
            points.push_back({.time = point.timeTicks, .value = point.value, .tension = point.tension,
                              .curve = point.curve, .flags = point.flags, .reserved = 0, .point_id = point.id});
        }
        if (!children.contains("event_streams"))
            children["event_streams"] = Payload::array();
        children["event_streams"].push_back(edit::defaultRow(store.db(), "event_streams", {
            {"id", allocated.next("event_streams")}, {"clip_id", take.clip}, {"channel", lane.channel},
            {"stream_kind", controllers::streamKind(lane.controller)},
            {"controller", controllers::validCc(lane.controller) ? Payload(lane.controller) : Payload(nullptr)},
            {"data", binary(writeStream<AutomationPoint>(FourCC::Controller, points, 1, StreamFlags::SortedByTime))},
        }));
    }

    const auto name = take.name.empty() && loop ? track.getColumn(3).getString() : take.name;
    auto row = edit::defaultRow(store.db(), "clips", {
        {"id", take.clip}, {"track_id", take.track}, {"kind", "midi"}, {"time_base", 0},
        {"name", name.empty() ? std::string("MIDI Recording") : name},
        {"pos_ticks", take.start}, {"length_ticks", take.length},
        {"loop_enabled", 1}, {"loop_start_ticks", 0}, {"loop_len_ticks", take.length},
    });
    return {{"id", take.clip}, {"row", std::move(row)}, {"children", std::move(children)},
            {"alias_links", Payload::array()}};
}

OpRequest recordingRows(const edit::RowEdits& rows, std::int64_t clip, const char* label) {
    OpRequest request;
    request.opType = "arranger.splice";
    request.payload = {{"id", clip}, {"changes", rows.changes()}};
    request.label = label;
    request.targetKind = "clip";
    request.targetId = clip;
    return request;
}

std::optional<std::vector<OpRequest>> prepareControllerOverdub(Store& store, const MidiLinearTake& take,
    std::int64_t clip, std::int64_t offset, clip_edit::CopyIds& ids, const char* label) {
    std::vector<OpRequest> requests;
    if (take.controllers.empty())
        return requests;
    const auto existing = controllers::readLanes(store, clip);
    if (!existing.ok)
        return std::nullopt;
    for (const auto& lane : take.controllers) {
        const auto found = std::find_if(existing.lanes.begin(), existing.lanes.end(), [&](const auto& entry) {
            return entry.channel == lane.channel && entry.controller == lane.controller;
        });
        auto points = std::vector<controllers::Point>(lane.points.begin(), lane.points.end());
        for (auto& point : points)
            point.timeTicks += offset;
        OpRequest request;
        if (found == existing.lanes.end()) {
            request = controllers::writeRequest({ids.next("event_streams"), clip, lane.channel, lane.controller}, points);
        } else {
            if (!found->error.empty() ||
                found->points.size() > StreamReader<AutomationPoint>::kMaxRecordsAtOnce - points.size())
                return std::nullopt;
            // The owner-side writer allocates point IDs without rewriting any existing records.
            for (auto& point : points)
                point.id = 0;
            auto prepared = controllers::prepareWrite(store, clip, lane.channel, lane.controller, points);
            if (!prepared.ok || prepared.address.id != found->id)
                return std::nullopt;
            request = std::move(prepared.request);
        }
        request.label = label;
        request.targetKind = "clip";
        request.targetId = clip;
        requests.push_back(std::move(request));
    }
    return requests;
}

struct OverdubSite {
    std::optional<std::int64_t> clip;
    std::optional<std::int64_t> sourceStart;
};
// An in-place overdub needs the recorded span to map to one unique source interval.
OverdubSite findOverdubSite(Store& store,const MidiLinearTake& take,bool needsNotes) {
    const auto end = take.start + take.length;
    const edit::TimeMap time(store.db());
    SQLite::Statement overlaps(store.db(),
        "SELECT id,time_base,alias_of,muted,EXISTS(SELECT 1 FROM clips AS linked WHERE linked.alias_of=clip.id) "
        "FROM clips AS clip WHERE track_id=? AND lane_id IS NULL AND "
        "((time_base=0 AND pos_ticks<? AND pos_ticks+length_ticks>?) OR "
        "(time_base=1 AND pos_ns<? AND pos_ns+length_ns>?))" +
        engine::excludeSlotClips(store.db(), "clip.id") + " ORDER BY id");
    overlaps.bind(1, take.track);
    overlaps.bind(2, end);
    overlaps.bind(3, take.start);
    overlaps.bind(4, time.nanos(end));
    overlaps.bind(5, time.nanos(take.start));
    for (const auto& [root, members] : freeze::groups(store.db()))
        if (root == take.track || std::any_of(members.begin(), members.end(),
                [&](const auto& member) { return member.id == take.track; }))
            throw std::runtime_error("cannot overdub inside a frozen group");
    if (!overlaps.executeStep())
        return {}; // a gap is an ordinary new recording

    const auto clipId = overlaps.getColumn(0).getInt64();
    const bool independent = overlaps.getColumn(1).getInt() == 0 && overlaps.getColumn(2).isNull() &&
                             overlaps.getColumn(3).getInt() == 0 && overlaps.getColumn(4).getInt() == 0;
    const auto single = !overlaps.executeStep();
    const auto read = single && independent ? engine::readClipDetails(store, clipId, true, true) : engine::ClipDetailsRead{};
    const auto* clip = read.clip ? &*read.clip : nullptr;
    constexpr auto tickLimit = std::int64_t{1} << 50;
    if (clip && clip->kind == "midi" && clip->posTicks && clip->lengthTicks && clip->contentOffsetTicks >= 0 &&
        clip->contentOffsetTicks <= tickLimit && *clip->posTicks >= 0 && *clip->posTicks <= tickLimit && *clip->posTicks <= take.start &&
        *clip->lengthTicks > 0 && *clip->lengthTicks <= tickLimit && end <= *clip->posTicks + *clip->lengthTicks) {
        const auto sourceStart = clip->contentOffsetTicks + (take.start - *clip->posTicks);
        const auto sourceEnd = sourceStart + take.length;
        const bool visible = clip->loopEnabled ?
            clip->loopLengthTicks && *clip->loopLengthTicks > 0 && *clip->loopLengthTicks <= tickLimit &&
                clip->loopStartTicks >= 0 && clip->loopStartTicks <= tickLimit &&
                clip->contentOffsetTicks + *clip->lengthTicks <= clip->loopStartTicks + *clip->loopLengthTicks :
            !clip->endMarkerTicks || sourceEnd <= *clip->endMarkerTicks;
        if (visible && (!needsNotes || clip->notesRecordSize == 0 || clip->notesRecordSize == sizeof(NoteRecord)))
            return {clipId,sourceStart};
    }
    return {clipId,std::nullopt};
}

// A repeating, linked, or partially overlapping clip keeps its take on a new lane.
bool prepareOverdub(Store& store, const MidiLinearTake& take, Payload& image, clip_edit::CopyIds& ids,
                    RecordingEdit& result, MidiLinearLanding& landing, const char* label) {
    const auto site=findOverdubSite(store,take,!take.notes.empty());
    if(!site.clip)return false;
    const auto clipId=*site.clip;
    if(site.sourceStart) {
        const auto sourceStart=*site.sourceStart;
        auto controllerOps = prepareControllerOverdub(store, take, clipId, sourceStart, ids, label);
        if (controllerOps) {
            const auto appendControllers = [&] {
                result.requests.insert(result.requests.end(), std::make_move_iterator(controllerOps->begin()),
                                       std::make_move_iterator(controllerOps->end()));
            };
            if (take.notes.empty()) {
                appendControllers();
                landing = {clipId, sourceStart, {}, false};
                return true;
            }
            auto captured = notes::captureNotes(store, clipId);
            if (captured.ok && !captured.hasStream())
                captured = notes::captureNotes(store, clipId, ids.next("event_streams"));
            std::uint64_t highestNoteId = 0;
            std::string error;
            for (const auto& record : captured.records()) {
                const auto note = notes::values(record, error);
                if (!note)
                    throw std::runtime_error(error);
                highestNoteId = std::max(highestNoteId, note->id);
            }
            if (captured.ok) {
                const auto& existing = notes::detail::SnapshotAccess::get(captured)->captured;
                for (const auto& row : existing.expressionRows)
                    highestNoteId = std::max(
                        highestNoteId,
                        notes::detail::expressionNoteId(row.at("note_id").get<std::int64_t>()));
            }
            if (captured.ok && highestNoteId <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) - take.notes.size()) {
                std::map<std::uint64_t, std::uint64_t> remap;
                auto& children = image.at("children");
                if (children.contains("note_expression"))
                    for (const auto& row : children.at("note_expression"))
                        remap.emplace(row.at("note_id").get<std::uint64_t>(), 0);
                notes::Diff diff;
                diff.added.reserve(take.notes.size());
                std::vector<std::uint64_t> newIds;
                newIds.reserve(take.notes.size());
                for (auto note : take.notes) {
                    const auto oldId = note.id;
                    note.id = ++highestNoteId;
                    note.start += sourceStart;
                    note.flags &= ~static_cast<std::uint32_t>(NoteFlags::HasExpression);
                    if (const auto found = remap.find(oldId); found != remap.end()) {
                        found->second = note.id;
                        note.flags |= NoteFlags::HasExpression;
                    }
                    auto record = notes::makeRecord(note, {}, error);
                    if (!record)
                        throw std::runtime_error(error);
                    diff.added.push_back(std::move(*record));
                    newIds.push_back(note.id);
                }
                auto prepared = notes::prepareDiff(captured, diff);
                if (!prepared.ok)
                    throw std::runtime_error(prepared.error);
                for (auto& request : prepared.requests) {
                    request.label = label;
                    result.requests.push_back(std::move(request));
                }
                if (!remap.empty()) {
                    edit::RowEdits expressions(store.db());
                    for (auto& row : children.at("note_expression")) {
                        const auto id = row.at("id").get<std::int64_t>();
                        row["clip_id"] = clipId;
                        row["note_id"] = remap.at(row.at("note_id").get<std::uint64_t>());
                        expressions.set("note_expression", id, std::move(row));
                    }
                    result.requests.push_back(recordingRows(expressions, clipId, label));
                }
                appendControllers();
                landing = {clipId, sourceStart, std::move(newIds), false};
                return true;
            }
        }
    }
    if (take.notes.empty() && take.controllers.empty()) {
        landing = {clipId, 0, {}, false};
        return true;
    }
    ids.reserve("clips", take.clip);
    const auto lane = ids.next("lanes");
    auto laneOp = createTakeLane(store, lane, take.track, "Overdub Take");
    laneOp.label = label;
    result.requests.push_back(std::move(laneOp));
    image.at("row")["lane_id"] = lane;
    edit::RowEdits rows(store.db());
    clip_edit::createImage(rows, image);
    result.requests.push_back(recordingRows(rows, take.clip, label));
    landing.inTakeLane = true;
    return true;
}

struct LoopMidiController {
    std::optional<std::int64_t> stream;
    std::uint64_t highest = 0;
    std::size_t incoming = 0;
};
struct LoopMidiTrack {
    const MidiLinearTake* destination = nullptr;
    std::size_t noteCount = 0;
    std::uint64_t highestNote = 0;
    std::map<std::pair<int,int>,LoopMidiController> controllers;
    MidiLinearLanding landing;
    notes::Snapshot notes;
};
constexpr auto midiRecordLabel = "Record MIDI";

bool captureLoopMidiSource(Store& store,const OverdubSite& site,LoopMidiTrack& track,clip_edit::CopyIds& ids) {
    if(!site.clip || !site.sourceStart)return false;
    const auto clip=*site.clip;
    if(track.noteCount) {
        track.notes=notes::captureNotes(store,clip);
        if(track.notes.ok && !track.notes.hasStream())
            track.notes=notes::captureNotes(store,clip,ids.next("event_streams"));
        if(!track.notes.ok)return false;
        std::string error;
        for(const auto& record:track.notes.records()) {
            const auto note=notes::values(record,error);
            if(!note)throw std::runtime_error(error);
            track.highestNote=std::max(track.highestNote,note->id);
        }
        const auto& captured=notes::detail::SnapshotAccess::get(track.notes)->captured;
        for(const auto& row:captured.expressionRows)
            track.highestNote=std::max(track.highestNote,notes::detail::expressionNoteId(row.at("note_id").get<std::int64_t>()));
        if(track.highestNote>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())-track.noteCount)
            return false;
    }
    if(!track.controllers.empty()) {
        const auto existing=controllers::readLanes(store,clip);
        if(!existing.ok)return false;
        for(const auto& lane:existing.lanes) {
            if(!lane.channel || !lane.controller || *lane.channel<0 || *lane.channel>=16 ||
               !controllers::validController(*lane.controller))continue;
            const auto found=track.controllers.find({static_cast<int>(*lane.channel),static_cast<int>(*lane.controller)});
            if(found==track.controllers.end())continue;
            auto& state=found->second;
            const StreamReader<AutomationPoint> stream(lane.data,FourCC::Controller);
            if(state.stream || !lane.error.empty() || !stream.ok() || stream.header().rec_size!=sizeof(AutomationPoint) ||
               lane.points.size()>StreamReader<AutomationPoint>::kMaxRecordsAtOnce-state.incoming)
                return false;
            state.stream=lane.id;
            for(const auto& point:lane.points)state.highest=std::max(state.highest,point.id);
            if(state.highest>std::numeric_limits<std::uint64_t>::max()-state.incoming)return false;
        }
    }
    track.landing={clip,*site.sourceStart,{},false,track.destination->track};
    return true;
}

void createLoopMidiDestination(Store& store,LoopMidiTrack& track,const OverdubSite& site,Payload image,
                               clip_edit::CopyIds& ids,std::vector<OpRequest>& requests) {
    const auto& take=*track.destination;
    track.landing={take.clip,0,{},site.clip.has_value(),take.track};
    track.highestNote=0;
    for(auto& [address,state]:track.controllers) {
        (void)address;
        state.stream.reset();
        state.highest=0;
    }
    if(track.noteCount) {
        track.notes=notes::captureNotesForNewClip(store,take.clip,ids.next("event_streams"));
        if(!track.notes.ok)throw std::runtime_error(track.notes.error);
    }
    if(track.landing.inTakeLane) {
        const auto lane=ids.next("lanes");
        auto create=createTakeLane(store,lane,take.track);
        create.label=midiRecordLabel;
        requests.push_back(std::move(create));
        image.at("row")["lane_id"]=lane;
    }
    image["children"]=Payload::object();
    edit::RowEdits rows(store.db());
    clip_edit::createImage(rows,image);
    requests.push_back(recordingRows(rows,take.clip,midiRecordLabel));
}

void addLoopMidiNotes(Store& store,LoopMidiTrack& track,const MidiLinearTake& take,const Payload& image,
                      std::vector<OpRequest>& requests) {
    if(take.notes.empty())return;
    auto& landing=track.landing;
    auto children=image.at("children");
    // Merged into a longer clip, a held note still ends at the loop end, so nothing past the braces changes (SC-565).
    const bool merged=landing.clip!=take.clip;
    std::map<std::uint64_t,std::int64_t> ends;
    for(const auto& note:take.notes)ends.emplace(note.id,merged?std::min(note.duration,take.length-note.start):note.duration);
    if(merged && children.contains("note_expression")) {
        auto rows=Payload::array();
        for(auto row:children.at("note_expression")) {
            const auto id=row.at("note_id").get<std::uint64_t>();
            const auto dimension=row.at("dimension").get<int>();
            const auto lane=std::find_if(take.expression.begin(),take.expression.end(),[&](const auto& found) {
                return found.noteId==id && static_cast<int>(found.dimension)==dimension;
            });
            std::vector<ExpressionPoint> points;
            std::copy_if(lane->points.begin(),lane->points.end(),std::back_inserter(points),
                         [&](const auto& point) { return point.time_ticks<=ends.at(id); });
            if(points.empty())continue;
            row["data"]=binary(writeStream<ExpressionPoint>(FourCC::Expression,points));
            rows.push_back(std::move(row));
        }
        children["note_expression"]=std::move(rows);
    }
    std::map<std::uint64_t,std::uint64_t> expressionIds;
    if(children.contains("note_expression"))
        for(const auto& row:children.at("note_expression"))expressionIds.emplace(row.at("note_id").get<std::uint64_t>(),0);
    notes::Diff diff;
    diff.added.reserve(take.notes.size());
    std::string error;
    for(auto note:take.notes) {
        const auto expression=expressionIds.find(note.id);
        note.duration=ends.at(note.id);
        note.id=++track.highestNote;
        note.start+=landing.sourceStart;
        note.flags&=~static_cast<std::uint32_t>(NoteFlags::HasExpression);
        if(expression!=expressionIds.end()) {
            expression->second=note.id;
            note.flags|=NoteFlags::HasExpression;
        }
        auto record=notes::makeRecord(note,{},error);
        if(!record)throw std::runtime_error(error);
        diff.added.push_back(std::move(*record));
        landing.noteIds.push_back(note.id);
    }
    const auto& baseline=*notes::detail::SnapshotAccess::get(track.notes);
    const auto planned=notes::detail::planRecords(baseline.baseline,diff);
    if(!planned.ok)throw std::runtime_error(planned.error);
    OpRequest notesRequest;
    if(!notes::detail::makeForwardRequest(baseline,planned,notesRequest,error))throw std::runtime_error(error);
    notesRequest.label=midiRecordLabel;
    requests.push_back(std::move(notesRequest));
    auto next=baseline.captured;
    if(next.creationRow)next.streamRow=std::exchange(next.creationRow,std::nullopt);
    next.streamRow->at("data")=binary(planned.bytes);
    if(!expressionIds.empty()) {
        edit::RowEdits expressions(store.db());
        for(auto row:children.at("note_expression")) {
            const auto id=row.at("id").get<std::int64_t>();
            row["clip_id"]=landing.clip;
            row["note_id"]=expressionIds.at(row.at("note_id").get<std::uint64_t>());
            next.expressionRows.push_back(row);
            expressions.set("note_expression",id,std::move(row));
        }
        requests.push_back(recordingRows(expressions,landing.clip,midiRecordLabel));
    }
    // Capture the exact image that the next pass will read, without changing SQL.
    track.notes=notes::detail::makeSnapshot(std::move(next));
    if(!track.notes.ok)throw std::runtime_error(track.notes.error);
}

void addLoopMidiControllers(LoopMidiTrack& track,const MidiLinearTake& take,clip_edit::CopyIds& ids,
                            std::vector<OpRequest>& requests) {
    for(const auto& lane:take.controllers) {
        auto& state=track.controllers.at({lane.channel,lane.controller});
        if(!state.stream)state.stream=ids.next("event_streams");
        std::vector<controllers::Point> points(lane.points.begin(),lane.points.end());
        for(auto& point:points) {
            point.id=++state.highest;
            point.timeTicks+=track.landing.sourceStart;
        }
        auto request=controllers::writeRequest({*state.stream,track.landing.clip,lane.channel,lane.controller},points);
        request.label=midiRecordLabel;
        request.targetKind="clip";
        request.targetId=track.landing.clip;
        requests.push_back(std::move(request));
    }
}

std::vector<std::vector<OpRequest>> prepareMidiLoopPasses(Store& store,std::span<const MidiLoopOverdubPass> passes,
    clip_edit::CopyIds& ids,std::vector<MidiLinearLanding>& landed,std::set<std::int64_t> reservedClips={}) {
    std::map<std::int64_t,std::size_t> trackIndices;
    std::vector<LoopMidiTrack> tracks;
    for(const auto& pass:passes) {
        std::set<std::int64_t> passTracks;
        for(const auto& take:pass.takes) {
            if(!passTracks.insert(take.track).second)throw std::runtime_error("MIDI loop track occurs twice in one pass");
            const auto [position,added]=trackIndices.try_emplace(take.track,tracks.size());
            if(added) {
                if(take.clip<=0 || !reservedClips.insert(take.clip).second || edit::row(store.db(),"clips",take.clip))
                    throw std::runtime_error("MIDI loop clip identity is occupied");
                ids.reserve("clips",take.clip);
                tracks.emplace_back().destination=&take;
            }
            auto& track=tracks[position->second];
            const auto& start=*track.destination;
            if(start.clip!=take.clip || start.start!=take.start || start.length!=take.length)
                throw std::runtime_error("MIDI loop passes must use one destination span and clip identity per track");
            if(take.notes.size()>static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())-track.noteCount)
                throw std::runtime_error("MIDI loop has too many notes");
            track.noteCount+=take.notes.size();
            for(const auto& lane:take.controllers) {
                auto& state=track.controllers[{lane.channel,lane.controller}];
                if(lane.points.size()>StreamReader<AutomationPoint>::kMaxRecordsAtOnce-state.incoming)
                    throw std::runtime_error("MIDI loop has too many controller points");
                state.incoming+=lane.points.size();
            }
        }
    }
    std::vector<std::vector<OpRequest>> groups(passes.size());
    for(std::size_t pass=0;pass<passes.size();++pass)for(const auto& take:passes[pass].takes) {
        if(take.notes.empty() && take.expression.empty() && take.controllers.empty())continue;
        auto& track=tracks[trackIndices.at(take.track)];
        auto& requests=groups[pass];
        const auto image=recordedMidiImage(store,take,ids,true);
        if(track.landing.track==0) {
            const auto site=findOverdubSite(store,take,track.noteCount!=0);
            if(!captureLoopMidiSource(store,site,track,ids))createLoopMidiDestination(store,track,site,image,ids,requests);
        }
        addLoopMidiNotes(store,track,take,image,requests);
        addLoopMidiControllers(track,take,ids,requests);
    }
    for(auto& track:tracks)if(track.landing.track!=0)landed.push_back(std::move(track.landing));
    return groups;
}
}
StagedTake stageTake(const engine::AudioRecordingResult& recorded,const fs::path& projectFolder,std::stop_token stop) {
    StagedTake result;
    try {
        if (audio::onAudioThread || !recorded.hasAttachableAudio() || recorded.loopSpec() ||
            recorded.directory().empty() || recorded.tracks.empty() || recorded.sampleRate < 8000 ||
            recorded.sampleRate > audio::kMaxDecodeRate)
            throw std::runtime_error("recording is not a completed linear take");
        auto staged = std::make_shared<StagedTake::Data>();
        staged->recorded = recorded;
        staged->folder = recordingFolder(projectFolder);
        requireRecordingFolder(staged->folder);
        fs::create_directory(staged->folder.parent_path());
        fs::create_directory(staged->folder);
        staged->publicationDirectory = reservePublication(staged->folder);
        staged->waves.reserve(recorded.tracks.size());
        std::map<std::string,std::size_t> copies;
        for (std::size_t index = 0; index < recorded.tracks.size(); ++index) {
            if (stop.stop_requested()) throw std::runtime_error("recording publication cancelled");
            const auto& track = recorded.tracks[index];
            const auto source = recorded.directory() / ("take-" + std::to_string(index) + ".wav");
            if (track.file != source || !track.channels || track.channels > audio::kMaxDecodeChannels)
                throw std::runtime_error("recording file is not its owned regular take");
            const auto proof = fileStamp(source);
            const auto hash = media::blake3File(source, stop);
            if (!hash) throw std::runtime_error("cannot verify recorded audio");
            if (const auto duplicate = copies.find(hash.hex); duplicate != copies.end()) {
                const auto& original = staged->waves[duplicate->second];
                if (fileStamp(source) != proof || track.channels != recorded.tracks[duplicate->second].channels)
                    throw std::runtime_error("duplicate recording changed or has inconsistent dimensions");
                staged->waves.push_back({source, original.staged, proof, original.stageProof, hash.hex, original.bits});
                continue;
            }
            const auto file = staged->publicationDirectory / ("asset-" + std::to_string(index) + ".wav");
            fs::copy_file(source, file, fs::copy_options::none);
            const auto stageProof = fileStamp(file);
            const auto stagedHash = media::blake3File(file, stop);
            if (!stagedHash || stagedHash.hex != hash.hex || fileStamp(source) != proof || fileStamp(file) != stageProof)
                throw std::runtime_error("recording changed while staging publication");
            audio::WavReader wave(file);
            if (wave.frames() != recorded.frames || wave.sampleRate() != recorded.sampleRate || wave.channels() != track.channels)
                throw std::runtime_error("recording dimensions changed before attachment");
            const auto bits = wave.format() == audio::WavFormat::Pcm16 ? 16 : wave.format() == audio::WavFormat::Pcm24 ? 24 : 32;
            staged->waves.push_back({source, file, proof, stageProof, hash.hex, bits});
            copies.emplace(hash.hex, index);
        }
        result.data_ = std::move(staged);
        result.ok = true;
    } catch (const std::exception& exception) { result.error = exception.what(); }
    return result;
}

bool configureRecovery(Store& store,engine::AudioRecordingSpec& spec,std::string& error) {
    try {
        if(audio::onAudioThread)throw std::runtime_error("configure recording recovery off callback");
        if(store.readOnly())throw std::runtime_error("project is read-only");
        const auto source=identity(store);
        if(source.empty())throw std::runtime_error("recording recovery needs a saved project");
        auto uuid=projectUuid(store.db());
        if(uuid.empty()) {
            SQLite::Statement persist(store.db(),
                "INSERT INTO adi_meta(key,value) VALUES('project_uuid',?) "
                "ON CONFLICT(key) DO UPDATE SET value=excluded.value WHERE COALESCE(adi_meta.value,'')=''");
            persist.bind(1,store.clientId());
            persist.exec();
            uuid=projectUuid(store.db());
        }
        spec.sourceProject=source;
        spec.recoveryProjectUuid=std::move(uuid);
        error.clear();
        return true;
    } catch(const std::exception& failure) {
        error=failure.what();
        return false;
    }
}
RecoveryTake recoverInterrupted(Store& store,const fs::path& recordingRoot,const fs::path& directory) {
    if (store.readOnly()) return {RecoveryStatus::Refused, {}, "project is read-only", {}};
    return prepareInterrupted(store,recordingRoot,directory,{},{});
}
RecoveryTake prepareInterrupted(Store& store,const fs::path& recordingRoot,const fs::path& directory,
                                std::string_view expectedRecording,std::stop_token stop) {
    RecoveryTake result;
    try {
        if(audio::onAudioThread)throw std::runtime_error("recover recording off callback");
        for(const auto& component:directory) {
            if(component=="..")
                throw std::runtime_error("recording path contains a parent traversal");
        }
        if(!expectedRecording.empty() && hasReceipt(store.db(), std::string(expectedRecording))) {
            result.status=RecoveryStatus::AlreadyPlaced;
            return result;
        }
        if(recordingRoot.empty() || directory.empty() || directory.filename().empty() ||
           fs::canonical(recordingRoot)!=fs::canonical(directory.parent_path()))
            throw std::runtime_error("recording directory is outside the known recording root");
        const auto root=fs::canonical(recordingRoot);
        const auto ownedDirectory=root/directory.filename();
        auto owned=engine::recording_recovery::openInactive(ownedDirectory);
        if (!expectedRecording.empty() && owned.plan.recordingId != expectedRecording)
            throw std::runtime_error("the interrupted take changed after launch");
        const auto source=identity(store);
        if(owned.plan.projectUuid!=projectUuid(store.db()) || !sameProjectFile(owned.plan.sourceProject,source))
            throw std::runtime_error("recording belongs to a different project");
        if(hasReceipt(store.db(),owned.plan.recordingId)) {
            result.status=RecoveryStatus::AlreadyPlaced;
            return result;
        }
        const bool midiAlreadyPlaced = hasMidiReceipt(store.db(), owned.plan.recordingId);
        checkRecordingDestinations(store.db(), owned.plan, !midiAlreadyPlaced);
        bool hasAudioStart = !owned.plan.targets.empty() && fs::exists(ownedDirectory / "start.json");
        std::optional<RecoveredMidi> midiRecovered;
        if(owned.plan.midi && !midiAlreadyPlaced) {
            try {
                auto journal = engine::recording_recovery::readMidiJournal(ownedDirectory, owned.plan.recordingId);
                const bool hasEvents = std::any_of(journal.records.begin(), journal.records.end(), [](const auto& rec) {
                    return rec.kind == engine::recording_recovery::MidiJournalRecord::Kind::NoteOn ||
                           rec.kind == engine::recording_recovery::MidiJournalRecord::Kind::Controller;
                });
                if(hasEvents) {
                    midiRecovered = RecoveredMidi{*owned.plan.midi, std::move(journal), owned.plan.recordingId,
                                                  owned.plan.projectUuid, ownedDirectory, owned.plan.sampleRate, {}, false};
                }
            } catch(const std::exception& unreadable) {
                if(!hasAudioStart)throw;
                const auto warning=std::string("The MIDI recorded beside this take could not be recovered (")+
                                   unreadable.what()+").";
                owned.warning=owned.warning.empty()?warning:owned.warning+" "+warning;
            }
        }
        // A crash before the first audio block reached the disk leaves only empty files. The launch
        // list offers that take for its MIDI, so the MIDI comes back alone. A take in which any
        // file holds audio keeps the rule below: nothing on disk is given up.
        if(hasAudioStart && midiRecovered) {
            bool anyAudio=false;
            for(std::size_t i=0;i<owned.plan.targets.size() && !anyAudio;++i) {
                const auto channels=static_cast<std::uint16_t>(owned.plan.targets[i].channels.size());
                anyAudio=engine::recording_recovery::inspectWave(ownedDirectory/("take-"+std::to_string(i)+".wav"),
                    owned.plan.identities.at(i),{owned.plan.sampleRate,channels,owned.plan.format}).frames!=0;
            }
            hasAudioStart=anyAudio;
        }
        if(hasAudioStart) {
            result.capture=engine::AudioRecordingResult::fromInterrupted(std::move(owned),ownedDirectory,source,stop);
            result.midi=std::move(midiRecovered);
        } else if(midiRecovered) {
            midiRecovered->audioMissing = !owned.plan.targets.empty();
            midiRecovered->ownership = std::move(owned.ownership);
            result.midi = std::move(midiRecovered);
        } else if(midiAlreadyPlaced) {
            result.status=RecoveryStatus::AlreadyPlaced;
            return result;
        } else {
            throw std::runtime_error("interrupted take contains no recoverable audio or MIDI");
        }
        result.status=RecoveryStatus::Ready;
    } catch(const std::exception& failure) {
        result.error=failure.what();
    }
    return result;
}
std::vector<engine::recording_recovery::LaunchTake> discoverInterrupted() {
    auto candidates = engine::recording_recovery::findLaunchTakes();
    std::vector<engine::recording_recovery::LaunchTake> admitted;
    for (auto &candidate : candidates) {
        try {
            StoreError error{};
            const auto project=Store::open(media::pathFromUtf8(candidate.sourceProject),error,true);
            if (!project || candidate.sourceProject!=identity(*project) ||
                candidate.projectUuid!=projectUuid(project->db()) ||
                hasReceipt(project->db(),candidate.recordingId) ||
                (!candidate.hasAudio && hasMidiReceipt(project->db(),candidate.recordingId))) continue;
            auto &db = project->db();
            SQLite::Statement title(db, "SELECT name FROM project WHERE id=1");
            if (title.executeStep()) candidate.projectName = title.getColumn(0).getString();
            SQLite::Statement track(db, "SELECT name FROM tracks WHERE id=?");
            for (const auto id : candidate.tracks) {
                track.bind(1, id);
                auto name = track.executeStep() ? track.getColumn(0).getString() : std::string{};
                if (name.empty()) name = "Track " + std::to_string(id);
                if (!candidate.trackNames.empty()) candidate.trackNames += ", ";
                candidate.trackNames += name;
                track.reset();
            }
            admitted.push_back(std::move(candidate));
        } catch(const std::exception&) {
            // A candidate whose project cannot be read stays in its private
            // recording folder, available when the project opens again.
        }
    }
    // Do not allow first Save to retire an unnamed source while another pending take
    // still binds that same project.
    std::map<std::string, std::size_t> byProject;
    std::map<std::string, std::size_t> byUuid;
    std::map<media::FileIdentity, std::size_t> byUntitled;
    for (const auto &item : admitted) {
        ++byProject[item.sourceProject];
        if (!item.projectUuid.empty()) ++byUuid[item.projectUuid];
        if (item.untitledSource) ++byUntitled[*item.untitledSource];
    }
    for (auto &item : admitted) {
        if (byProject[item.sourceProject] > 1 ||
            (!item.projectUuid.empty() && byUuid[item.projectUuid] > 1) ||
            (item.untitledSource && byUntitled[*item.untitledSource] > 1))
            item.untitledSource.reset();
    }
    return admitted;
}
engine::AudioRecordingResult captureMemory(Store& store,const engine::AudioMemorySnapshot& memory,
    std::int64_t track,std::int64_t timelineStartSample,const fs::path& workFolder) {
    try {
        if(audio::onAudioThread)throw std::runtime_error("capture audio memory off callback");
        if(store.readOnly())throw std::runtime_error("project is read-only");
        return engine::AudioRecordingResult::fromMemory(memory,{workFolder,identity(store),track,timelineStartSample});
    }catch(const std::exception& exception) {
        engine::AudioRecordingResult result;result.failure=engine::RecordingFailure::InvalidCapture;result.error=exception.what();return result;
    }
}
std::vector<RecordingEdit::PreparedSource> RecordingEdit::prepareSources(Store& store,const engine::AudioRecordingResult& recorded,
    std::span<const ClipIds> ids,RecordingEdit& result,std::span<const std::size_t> sourceIndices,
    const StagedTake* staged) {
    if(store.readOnly())throw std::runtime_error("project is read-only");
    if(audio::onAudioThread)throw std::runtime_error("prepare recording off callback");
    result.sourceProject=identity(store);result.owner_=&store;result.client_=store.clientId();
    if(recorded.sourceProject().empty() || recorded.sourceProject()!=result.sourceProject)throw std::runtime_error("recording belongs to a different project");
    if(!recorded.recordingId().empty()) {
        if(recorded.recoveryProjectUuid()!=projectUuid(store.db()))
            throw std::runtime_error("recording project identity changed");
        if(hasReceipt(store.db(),recorded.recordingId()))
            throw std::runtime_error("recording is already placed");
    }
    if(!recorded.hasAttachableAudio() || recorded.sampleRate<8000 || recorded.sampleRate>768000 ||
       recorded.startSample<0 || recorded.frames>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()-recorded.startSample) ||
       ids.size()!=recorded.tracks.size() || ids.empty() || recorded.directory().empty())throw std::runtime_error("recording is not a completed attachable take");
    result.options.expectHead.emplace(OpJournal(store).headSeq());
    if (store.projectFileMoved()) throw std::runtime_error(kProjectMoved);
    const auto projectFolder = media::projectFolder(store);
    const auto folder = recordingFolder(projectFolder);
    requireRecordingFolder(folder);
    auto files=std::make_shared<RecordingEdit::Files>();files->source=recorded;result.files_=files;
    if (staged) {
        if (!staged->data_ || staged->data_->folder != folder || staged->data_->waves.size() != ids.size())
            throw std::runtime_error("staged recording belongs to a different project folder");
        files->stagedTake = staged->data_;
    } else {
        fs::create_directory(folder.parent_path());
        fs::create_directory(folder);
    }
    const auto ownedFolder=fs::weakly_canonical(folder);
    RecordingFileNames names(folder);
    const auto chosen = sourceIndices.empty() ? ids.size() : sourceIndices.size();
    // Keep the original WAVs available for tracks that could not be placed.
    files->keepPrivate = chosen != ids.size();
    std::set<std::int64_t> clipIds,mediaIds;std::map<std::string,std::int64_t> capturedMedia;
    std::vector<PreparedSource> sources;
    sources.reserve(chosen);
    for(std::size_t ordinal=0;ordinal<chosen;++ordinal) {
        const auto index = sourceIndices.empty() ? ordinal : sourceIndices[ordinal];
        const auto& target=recorded.tracks[index];const auto& wanted=ids[index];
        if(wanted.clip<=0 || wanted.media<=0 || !clipIds.insert(wanted.clip).second || !mediaIds.insert(wanted.media).second)
            throw std::runtime_error("recording needs distinct positive clip and media allocation ids");
        const auto expected=recorded.directory()/("take-"+std::to_string(index)+".wav");
        if(target.file!=expected || !fs::is_regular_file(fs::symlink_status(expected)))throw std::runtime_error("recording file is not its owned regular take");
        SQLite::Statement track(store.db(),"SELECT kind,locked,name FROM tracks WHERE id=?");track.bind(1,target.trackId);
        if(!track.executeStep() || track.getColumn(0).getString()!="audio" || track.getColumn(1).getInt()!=0)
            throw std::runtime_error("recording target is gone, locked or not an audio track");
        const auto trackName = wanted.trackName.empty() ? track.getColumn(2).getString() : wanted.trackName;
        if (staged) {
            // The worker established exact bytes and native WAV dimensions.
            // Reads here are project metadata only, even for a reused hash.
            const auto& wave = files->stagedTake->waves[index];
            if (const auto duplicate = capturedMedia.find(wave.hash); duplicate != capturedMedia.end()) {
                files->assets.push_back({wave.source, {}, {}, wave.hash, wave.sourceProof});
                sources.push_back({duplicate->second, std::nullopt,trackName});
                continue;
            }
            SQLite::Statement known(store.db(), "SELECT id,embedded OR EXISTS(SELECT 1 FROM media_blobs WHERE media_id=m.id) "
                                                "FROM media_files m WHERE hash_blake3=?");
            known.bind(1, wave.hash);
            const bool reused = known.executeStep();
            const auto mediaId = reused ? known.getColumn(0).getInt64() : wanted.media;
            const auto file = names.next(trackName);
            Payload paths{{"rel_path", media::pathUtf8(file.lexically_relative(projectFolder))}, {"abs_path_hint", nullptr}, {"missing", 0}};
            OpRequest request;
            request.label = "Record Audio";
            std::optional<Payload> previous;
            if (reused) {
                if (known.getColumn(1).getInt() != 0) throw std::runtime_error("extract embedded media first");
                // Undo may restore an original locator into this private take.
                previous = media::mediaRow(store.db(), mediaId);
                for (const auto* column : {"rel_path", "abs_path_hint"}) {
                    if (previous->at(column).is_null()) continue;
                    const auto raw = previous->at(column).get<std::string>();
                    const auto old = media::pathFromUtf8(raw);
                    const auto cand = media::isAbsolutePathText(raw, old) ? old : (projectFolder / old);
                    std::string pathErr;
                    if (!media::pathAllowedFromProject(projectFolder, cand, raw, pathErr)) continue;
                    std::error_code ec;
                    if (fs::weakly_canonical(cand.parent_path(), ec) == fs::weakly_canonical(recorded.directory(), ec) && !ec)
                        files->keepPrivate = true;
                }
                request.opType = "media.relink";
                request.payload = {{"id", mediaId}, {"hash", wave.hash}, {"paths", std::move(paths)}};
            } else {
                const auto frames = static_cast<std::int64_t>(recorded.frames);
                const auto rate = static_cast<std::int64_t>(recorded.sampleRate);
                constexpr std::int64_t billion = 1000000000;
                if (frames / rate > (std::numeric_limits<std::int64_t>::max() - billion) / billion)
                    throw std::runtime_error("audio duration exceeds the supported timeline");
                const auto duration = (frames / rate) * billion + (frames % rate) * billion / rate;
                if (wave.stageProof.size > static_cast<std::uintmax_t>(std::numeric_limits<std::int64_t>::max()))
                    throw std::runtime_error("media size exceeds signed 64-bit range");
                paths.update({{"hash_blake3", wave.hash}, {"orig_name", media::pathUtf8(file.filename())},
                              {"sample_rate", rate}, {"channels", target.channels}, {"frames", frames},
                              {"duration_ns", duration}, {"format", "wav"}, {"bit_depth", wave.bits},
                              {"size_bytes", static_cast<std::int64_t>(wave.stageProof.size)}, {"imported_utc", 0}, {"peaks", nullptr}});
                request.opType = "media.import";
                request.payload = {{"id", mediaId}, {"row", std::move(paths)}};
            }
            capturedMedia.emplace(wave.hash, mediaId);
            files->assets.push_back({wave.source, wave.staged, file, wave.hash, wave.sourceProof, wave.stageProof,
                                     {}, mediaId, std::move(previous)});
            sources.push_back({mediaId, std::move(request),trackName});
            continue;
        }
        {audio::WavReader source(expected);if(source.frames()!=recorded.frames || source.sampleRate()!=recorded.sampleRate || source.channels()!=target.channels)
            throw std::runtime_error("recording dimensions changed before attachment");}
        const auto hash=media::blake3File(expected);if(!hash)throw std::runtime_error("cannot verify recorded audio");
        std::int64_t mediaId=0;
        std::optional<OpRequest> mediaEdit;
        if(const auto found=capturedMedia.find(hash.hex);found!=capturedMedia.end()) {
            mediaId=found->second;files->assets.push_back({expected,{},{},hash.hex});
        }
        else {
            OpRequest request;const auto imported=media::prepareImport(store,expected,wanted.media,0,request);
            if(!imported.ok || !imported.audio)throw std::runtime_error(imported.error.empty()?"cannot capture recorded media":imported.error);
            if(imported.audio->frames!=static_cast<std::int64_t>(recorded.frames) || imported.audio->sampleRate!=recorded.sampleRate || imported.audio->channels!=target.channels)
                throw std::runtime_error("recording dimensions changed during media capture");
            mediaId=imported.mediaId;
            const auto existing=imported.existing?media::mediaRow(store.db(),mediaId):Payload{};
            const auto& capturedHash=imported.existing?existing.at("hash_blake3"):request.payload.at("row").at("hash_blake3");
            if(capturedHash!=hash.hex)throw std::runtime_error("recorded file changed during media capture");
            capturedMedia.emplace(hash.hex,mediaId);
            if(imported.existing) {
                std::string pathError;
                const auto oldPath=media::resolveMedia(projectFolder,existing,pathError);
                if(!oldPath.empty()) {
                    const auto oldFolder=fs::weakly_canonical(oldPath.parent_path());
                    if(oldFolder==fs::weakly_canonical(recorded.directory()))files->keepPrivate=true;
                    if(request.opType.empty() && oldFolder==ownedFolder &&
                       fs::is_regular_file(fs::symlink_status(oldPath))) {
                        // The pool already has this content on the project volume.
                        // Revalidate the file at commit without moving or duplicating it.
                        files->assets.push_back({expected,{},oldPath,hash.hex});
                        sources.push_back({mediaId,{},trackName});
                        continue;
                    }
                }
            }
            const auto targetFile=names.next(trackName);
            const auto relative=media::pathUtf8(targetFile.lexically_relative(projectFolder));
            Payload paths={{"rel_path",relative},{"abs_path_hint",nullptr},{"missing",0}};
            if(request.opType=="media.import") {
                request.payload["row"].update(paths);
                request.payload["row"]["orig_name"]=media::pathUtf8(targetFile.filename());
            } else {request.opType="media.relink";request.payload={{"id",mediaId},{"hash",hash.hex},{"paths",paths}};}
            if(files->publicationDirectory.empty())files->publicationDirectory=reservePublication(folder);
            const auto stageFile=files->publicationDirectory/("asset-"+std::to_string(index)+".wav");fs::copy_file(expected,stageFile,fs::copy_options::none);
            const auto stagedHash=media::blake3File(stageFile);if(!stagedHash || stagedHash.hex!=hash.hex)throw std::runtime_error("recording changed while staging publication");
            files->assets.push_back({expected,stageFile,targetFile,hash.hex});
            request.label="Record Audio";
            mediaEdit=std::move(request);
        }
        sources.push_back({mediaId,std::move(mediaEdit),trackName});
    }
    return sources;
}
RecordingEdit prepareCommit(Store& store,const engine::AudioRecordingResult& recorded,std::span<const ClipIds> ids,
                            std::int64_t placementOffsetSamples) {
    return prepareCommit(store, recorded, ids, {}, placementOffsetSamples);
}

RecordingEdit prepareCommit(Store& store, const engine::AudioRecordingResult& recorded, std::span<const ClipIds> ids,
                            std::span<const MidiLinearTake> midi, std::int64_t placementOffsetSamples, bool edgeFades) {
    return RecordingEdit::prepareLinear(store, &recorded, ids, midi, recorded.sampleRate, placementOffsetSamples, nullptr, edgeFades);
}

RecordingEdit prepareMidiLinearCommit(Store& store, std::span<const MidiLinearTake> midi, double sampleRate) {
    return RecordingEdit::prepareLinear(store, nullptr, {}, midi, sampleRate, 0);
}

std::vector<std::int64_t> RecordingEdit::prepareSlotFiles(Store& store, std::string_view sourceProject,
    const engine::AudioRecordingResult* audio, std::span<const ClipIds> ids, RecordingEdit& result,
    const StagedTake* staged) {
    const auto project = identity(store);
    if (sourceProject.empty() || sourceProject != project)
        throw std::runtime_error("slot recording belongs to a different project");
    std::vector<std::int64_t> media;
    if (audio) {
        if (staged && (!staged->ok || !staged->data_ || staged->data_->recorded.directory() != audio->directory()))
            throw std::runtime_error("staged audio does not belong to this recorded slot take");
        auto sources = prepareSources(store, *audio, ids, result, {}, staged);
        media.reserve(sources.size());
        for (auto& source : sources) {
            media.push_back(source.mediaId);
            if (source.mediaEdit) result.requests.push_back(std::move(*source.mediaEdit));
        }
    } else {
        if (staged) throw std::runtime_error("MIDI-only slot recording has no staged media");
        result.sourceProject = project;
        result.owner_ = &store;
        result.client_ = store.clientId();
        result.options.expectHead.emplace(OpJournal(store).headSeq());
        result.files_ = std::make_shared<Files>();
    }
    result.files_->slotPlacement = true;
    return media;
}

std::int64_t RecordingEdit::slotTickAt(const engine::TempoMap& clock, std::int64_t sample, std::uint32_t rate) {
    return tickAt(clock, sample, rate);
}

Payload RecordingEdit::slotAudioImage(Store& store, const engine::TempoMap& clock, const ClipIds& ids,
    std::int64_t track, std::int64_t media, std::int64_t frames, std::int64_t ticks, std::uint32_t rate) {
    const RecordedPiece piece{ids.clip, 0, frames, 0, ids.name.empty() ? "Recording" : ids.name,
                              std::pair<std::int64_t, std::int64_t>{0, ticks}};
    auto image = recordedImage(store, clock, piece, track, media, rate);
    if (image.at("children").at("audio_clips").front().at("warp_enabled") == 1) {
        auto& row = image.at("row");
        row["loop_enabled"] = 1;
        row["loop_start_ticks"] = 0;
        row["loop_len_ticks"] = ticks;
    }
    return image;
}

Payload RecordingEdit::slotMidiImage(Store& store, const MidiLinearTake& take, clip_edit::CopyIds& allocated) {
    return recordedMidiImage(store, take, allocated);
}

namespace {
struct PunchEdge {
    std::int64_t track, take, boundary, inside;
    bool entering;
};

const Payload* firstChild(const Payload& image, const char* table) {
    const auto& children = image.at("children");
    const auto child = children.find(table);
    return child == children.end() || child->empty() ? nullptr : &child->front();
}

bool preservesOldFade(const Payload& image, const edit_plan::MaterialState& original,
                      const edit::TimeMap& time, const PunchEdge& edge) {
    const auto& clip = image.at("row");
    const auto* audio = firstChild(image, "audio_clips");
    if (audio == nullptr) return false;
    const auto origin = original.span.begin;
    if (audio->at("warp_enabled") != 0) {
        const auto* clock = firstChild(image, "clip_warp_fade_domains");
        const auto* field = edge.entering ? "out_begin_ticks" : "in_end_ticks";
        if (clock == nullptr || clock->at(field).is_null()) return true;
        const auto offset = adi::detail::signedInteger(clip.at("content_offset_ticks"));
        const auto bound = edit::addTime(origin, adi::detail::signedInteger(clock->at(field)) - offset);
        return edge.entering ? bound >= edge.boundary : bound <= edge.boundary;
    }
    const auto* clock = firstChild(image, "clip_playback_details");
    const auto* field = edge.entering ? "out_begin_ns" : "in_end_ns";
    if (clock == nullptr || clock->at(field).is_null()) return true;
    const auto offset = adi::detail::signedInteger(clock->at("content_offset_ns"));
    const auto bound = edit::addTime(original.physicalSpan.begin, adi::detail::signedInteger(clock->at(field)) - offset);
    const auto edgeNanos = time.nanos(edge.boundary);
    return edge.entering ? bound >= edgeNanos : bound <= edgeNanos;
}

struct PunchBlend {
    std::int64_t neighbor, take, ticks;
    bool entering;
    Payload image;
};

std::optional<PunchBlend> capturePunchBlend(Store& store, const rows::Model& model, const edit::TimeMap& time,
    const edit_plan::Description& description, const PunchEdge& edge, double rate) {
    const auto seam = time.nanos(edge.boundary);
    const auto inner = time.nanos(edge.inside);
    const edit_plan::MaterialState* original = nullptr;
    const edit_plan::MaterialState* survivor = nullptr;
    std::int64_t otherSide = 0;
    for (const auto& effect : description.effects) {
        if (!effect.before || effect.before->lane.track != edge.track || effect.before->lane.lane ||
            effect.before->physicalSpan.begin >= seam || effect.before->physicalSpan.end <= seam)
            continue;
        const auto audible = clip_edit::detail::playableCompSpan(store, model, effect.before->id, time);
        if (!audible || audible->first >= seam || audible->second <= seam) continue;
        const auto retained = std::ranges::find_if(effect.after, [&](const auto& piece) {
            return (edge.entering ? piece.physicalSpan.end : piece.physicalSpan.begin) == seam;
        });
        if (retained == effect.after.end() || survivor != nullptr) return {};
        original = &*effect.before;
        survivor = &*retained;
        otherSide = edge.entering ? std::min(inner, audible->second) : std::max(inner, audible->first);
    }
    if (original == nullptr || survivor == nullptr) return {};

    // Choose a musical inner edge that stays inside both audible spans and the
    // captured take. Warp uses these same ticks for its source-domain fade.
    auto otherTick = time.ticks(otherSide);
    if (!edge.entering && time.nanos(otherTick) < otherSide)
        otherTick = edit::addTime(otherTick, 1);
    const auto width = edge.entering ? otherTick - edge.boundary : edge.boundary - otherTick;
    if (width <= 0) return {};
    try {
        OpContext context{store, store.db()};
        auto image = clip_edit::captureImage(context, original->id);
        edit_plan::detail::freezeImage(store, image, time, rate);
        if (!preservesOldFade(image, *original, time, edge)) return {};
        const auto native = survivor->nativeClock == edit_plan::PlacementClock::Ticks ? otherTick : time.nanos(otherTick);
        const auto nativeBegin = edge.entering ? survivor->nativeSpan.begin : native;
        const auto nativeEnd = edge.entering ? native : survivor->nativeSpan.end;
        edit_plan::detail::trimFrozenImage(image, nativeBegin, nativeEnd, time, rate);
        return PunchBlend{survivor->id, edge.take, width, edge.entering, std::move(image)};
    } catch (const std::exception&) {
        return {};
    }
}

void keepPunchOverlap(Store& store, Payload& changes, const PunchBlend& blend) {
    const auto delta = [&](const char* table) -> Payload* {
        for (auto& entry : changes) {
            if (entry.at("table") == table && entry.at("id") == blend.neighbor) return &entry;
        }
        return nullptr;
    };
    auto* retained = delta("clips");
    if (retained == nullptr || retained->at("after").is_null())
        throw std::runtime_error("the punch neighbor lost its captured placement");
    auto& row = retained->at("after");
    for (const char* key : {"pos_ticks", "length_ticks", "pos_ns", "length_ns", "content_offset_ticks"})
        row[key] = blend.image.at("row").at(key);

    if (const auto* captured = firstChild(blend.image, "clip_playback_details")) {
        if (auto* change = delta("clip_playback_details")) {
            change->at("after")["content_offset_ns"] = captured->at("content_offset_ns");
        } else {
            const auto saved = edit::row(store.db(), "clip_playback_details", blend.neighbor);
            auto clock = saved ? *saved : *captured;
            clock["clip_id"] = blend.neighbor;
            clock["content_offset_ns"] = captured->at("content_offset_ns");
            if (!saved || clock != *saved)
                changes.push_back({{"table", "clip_playback_details"}, {"id", blend.neighbor},
                                   {"before", saved.value_or(Payload{})}, {"after", std::move(clock)}});
        }
    }
}

void addPunchOverlaps(Store& store, clip_edit::PreparedEdit& placement, const edit_plan::Description& description,
                      std::span<const PunchEdge> edges, double rate, const char* label) {
    if (edges.empty()) return;
    const auto model = rows::readModel(store);
    const edit::TimeMap time(store.db());
    if (placement.requests.size() != 1 || placement.requests.front().opType != "arranger.splice")
        throw std::runtime_error("unexpected recording placement for a punch transition");
    auto& changes = placement.requests.front().payload.at("changes");
    std::vector<OpRequest> fades;
    for (const auto& edge : edges) {
        const auto blend = capturePunchBlend(store, model, time, description, edge, rate);
        if (!blend) continue;
        keepPunchOverlap(store, changes, *blend);
        const auto addFade = [&](std::int64_t id, bool incoming) {
            OpRequest request;
            request.opType = "clip.setFades";
            request.payload = {{"id", id}, {incoming ? "in" : "out",
                {{"ticks", blend->ticks}, {"curve", 3}, {"tension", nullptr}, {"shape", Payload::array()}}}};
            request.label = label;
            request.targetKind = "clip";
            request.targetId = id;
            fades.push_back(std::move(request));
        };
        addFade(blend->neighbor, !blend->entering);
        addFade(blend->take, blend->entering);
    }
    for (auto& fade : fades) placement.requests.push_back(std::move(fade));
}
} // namespace

RecordingEdit RecordingEdit::prepareLinear(Store& store, const engine::AudioRecordingResult* audioTake,
                                           std::span<const ClipIds> ids, std::span<const MidiLinearTake> midi,
                                           double sampleRate, std::int64_t placementOffsetSamples, const StagedTake* staged,
                                           bool edgeFades) {
    RecordingEdit result;
    try {
        if (store.readOnly())
            throw std::runtime_error("project is read-only");
        if (audio::onAudioThread)
            throw std::runtime_error("prepare recording off callback");
        if (!audioTake && midi.empty())
            throw std::runtime_error("recording has no takes to place");
        Read read(store.db());
        const char* label = midi.empty() ? "Record Audio" : audioTake ? "Record" : "Record MIDI";
        clip_edit::CopyIds allocated(store.db());
        std::vector<std::int64_t> trackIds;
        std::vector<PunchEdge> punchEdges;
        edit_plan::detail::PlacementBatch batch;
        auto first = std::numeric_limits<std::int64_t>::max();
        std::int64_t last = 0;
        const auto place = [&](Payload image, std::int64_t track, std::int64_t begin, std::int64_t end) {
            trackIds.push_back(track);
            batch.incoming.push_back(std::move(image));
            batch.clear.push_back({{track, std::nullopt}, {begin, end}});
            first = std::min(first, begin);
            last = std::max(last, end);
        };
        if (audioTake) {
            const auto& recorded = *audioTake;
            if (recorded.loopSpec())
                throw std::runtime_error("loop recording needs take-pass publication; linear attachment is not permitted");
            const auto& punch = recorded.punchWindow();
            const auto tempo = tempoOf(store, !punch.active());
            constexpr auto ceiling = std::numeric_limits<std::int64_t>::max();
            if (!recorded.hasAttachableAudio() || recorded.frames > static_cast<std::uint64_t>(ceiling) || recorded.startSample < 0 ||
                recorded.frames > static_cast<std::uint64_t>(ceiling - recorded.startSample) ||
                recorded.sampleRate < 8000 || recorded.sampleRate > 768000)
                throw std::runtime_error("recording is not a completed attachable take");
            if (ids.empty() || ids.size() != recorded.tracks.size())
                throw std::runtime_error("recording needs one clip and media allocation per captured track");
            struct Placement {
                engine::RecordedPass range;
                std::int64_t beginTick, endTick;
            };
            std::vector<Placement> placements;
            std::vector<std::size_t> sourceIndices;
            placements.reserve(ids.size());
            sourceIndices.reserve(ids.size());
            for (std::size_t index = 0; index < ids.size(); ++index) {
                const auto offset = recorded.tracks[index].placementOffsetSamples.value_or(placementOffsetSamples);
                const auto range = engine::recordingPlacementRange(recorded.startSample, recorded.frames, offset, punch,
                                                                   recorded.songDelaySamples);
                if (!range) {
                    // A corrected start the song clock can hold, with no frame left to place: every
                    // frame fell outside the punch, or before the song's start.
                    const auto corrected = engine::recordingPlacementStart(recorded.startSample, offset);
                    const bool fits = corrected && *corrected <= ceiling - static_cast<std::int64_t>(recorded.frames);
                    if (fits)
                        continue;
                    throw std::runtime_error("recording latency placement overflows the song clock");
                }
                // Several ticks can project to the same sample. Prefer the authored brace at a clipped edge.
                const auto beginTick = punch.in && range->timelineStartSample == punch.in->sample
                    ? punch.in->tick : tickAt(tempo, range->timelineStartSample, recorded.sampleRate);
                const auto endTick = punch.out && range->timelineEndSample == punch.out->sample
                    ? punch.out->tick : tickAt(tempo, range->timelineEndSample, recorded.sampleRate);
                if (endTick <= beginTick)
                    throw std::runtime_error("recording has no representable musical extent");
                placements.push_back({*range, beginTick, endTick});
                sourceIndices.push_back(index);
            }
            if (placements.empty()) {
                result.audioOutsidePunch = true;
                throw std::runtime_error(punch.active() ? "no audio remains within the compensated punch range"
                                                       : "the take ended before its latency-corrected start");
            }
            if (punch.in)
                validatePunchBoundary(tempo, *punch.in, recorded.sampleRate);
            if (punch.out)
                validatePunchBoundary(tempo, *punch.out, recorded.sampleRate);
            auto sources = prepareSources(store, recorded, ids, result, sourceIndices, staged);
            for (std::size_t ordinal = 0; ordinal < placements.size(); ++ordinal) {
                const auto index = sourceIndices[ordinal];
                const auto& target = recorded.tracks[index];
                const auto& wanted = ids[index];
                const auto& [range, beginTick, endTick] = placements[ordinal];
                auto& source = sources[ordinal];
                if (source.mediaEdit) {
                    source.mediaEdit->label = label;
                    result.requests.push_back(std::move(*source.mediaEdit));
                }
                const RecordedPiece take{wanted.clip, range.timelineStartSample, range.timelineEndSample,
                    range.sourceStartFrame, wanted.name.empty() ? std::string("Recording") : wanted.name,
                    std::pair{beginTick, endTick}};
                auto image = recordedImage(store, tempo, take, target.trackId, source.mediaId, recorded.sampleRate);
                if (edgeFades) edit_plan::detail::writeEdgeFades(image, true, true, edit::TimeMap(tempo));
                place(std::move(image), target.trackId, beginTick, endTick);
                const auto width = std::min<std::int64_t>((recorded.sampleRate + 50) / 100,
                    (range.timelineEndSample - range.timelineStartSample) / 2);
                if (width > 0 && punch.in && range.timelineStartSample == punch.in->sample)
                    punchEdges.push_back({target.trackId, wanted.clip, beginTick,
                        tickAt(tempo, range.timelineStartSample + width, recorded.sampleRate), true});
                if (width > 0 && punch.out && range.timelineEndSample == punch.out->sample)
                    punchEdges.push_back({target.trackId, wanted.clip, endTick,
                        tickAt(tempo, range.timelineEndSample - width, recorded.sampleRate), false});
                result.placedAudioClips.push_back(wanted.clip);
            }
        } else {
            result.sourceProject = identity(store);
            result.owner_ = &store;
            result.client_ = store.clientId();
            result.options.expectHead.emplace(OpJournal(store).headSeq());
            result.files_ = std::make_shared<Files>();
        }
        for (const auto& take : midi) {
            auto image = recordedMidiImage(store, take, allocated);
            MidiLinearLanding landing;
            landing.clip = take.clip;
            landing.noteIds.reserve(take.notes.size());
            for (const auto& note : take.notes)
                landing.noteIds.push_back(note.id);
            if (!take.overdub || !prepareOverdub(store, take, image, allocated, result, landing, label))
                place(std::move(image), take.track, take.start, take.start + take.length);
            result.midiLandings.push_back(std::move(landing));
        }
        if (batch.incoming.empty()) {
            result.ok = true;
            return result;
        }

        // Resolve every replacement in one splice. Existing material is cut
        // around the take and any surviving fragments get distinct row IDs.
        auto scope = edit_plan::materialScope(trackIds, edit_plan::PlacementClock::Ticks, {first, last});
        scope.domains = edit_plan::Domains::Clips;
        edit_plan::Options placement{sampleRate, {}};
        placement.policy.automationFollowsClips = false;
        placement.policy.edgeFades = edgeFades; // the clips the take cuts, in the same Undo
        auto prepared = edit_plan::detail::prepareCaptured(store, scope, std::move(batch), placement, allocated, label);
        if (!prepared.ok)
            throw std::runtime_error(prepared.error);
        const auto changes = edit_plan::describe(prepared);
        if (!changes.ok)
            throw std::runtime_error(changes.error);
        addPunchOverlaps(store, prepared, changes, punchEdges, sampleRate, label);
        for (auto& request : prepared.requests)
            result.requests.push_back(std::move(request));

        // The comp still replaces just the covered span. Keep each displaced
        // original whole in a lane from the same transaction, including the
        // offsets, fades, note streams and expression it had before the cut.
        std::map<std::int64_t, std::int64_t> lanes;
        OpContext context{store, store.db()};
        edit::RowEdits archived(store.db());
        for (const auto& effect : changes.effects) {
            if (!effect.before || effect.before->lane.lane)
                continue;
            const auto track = effect.before->lane.track;
            auto original = clip_edit::captureImage(context, effect.before->id);
            const auto& row = original.at("row");
            const bool alias = !row.at("alias_of").is_null();
            // A concrete audio clip has all of its source rows even when it
            // is linked for editing. An unresolved alias has no take to copy.
            if (alias && (row.at("kind") != "audio" || original.at("children").at("audio_clips").empty()))
                continue;
            auto [lane, inserted] = lanes.try_emplace(track, 0);
            if (inserted) {
                lane->second = allocated.next("lanes");
                auto request = createTakeLane(store, lane->second, track, "Previous Take");
                request.label = label;
                result.requests.push_back(std::move(request));
            }
            auto copy = clip_edit::cloneImage(original, allocated.next("clips"), allocated);
            copy.at("row")["lane_id"] = lane->second;
            if (alias)
                copy.at("row")["alias_of"] = nullptr; // The splice may have deleted the linked source.
            clip_edit::createImage(archived, copy);
        }
        if (!lanes.empty())
            result.requests.push_back(recordingRows(archived, 0, label));
        result.ok = true;
    } catch (const std::exception& exception) {
        result.error = exception.what();
    }
    return result;
}
RecordingEdit prepareStagedCommit(Store& store,const StagedTake& staged,std::span<const ClipIds> ids,
                                  std::int64_t placementOffsetSamples) {
    return prepareStagedCommit(store, staged, ids, {}, placementOffsetSamples);
}

RecordingEdit prepareStagedCommit(Store& store,const StagedTake& staged,std::span<const ClipIds> ids,
                                  std::span<const MidiLinearTake> midi,std::int64_t placementOffsetSamples,bool edgeFades) {
    if (!staged.ok || !staged.data_) {
        RecordingEdit refused;
        refused.error = staged.error.empty() ? "recording staging has not completed" : staged.error;
        return refused;
    }
    const auto& recorded = staged.data_->recorded;
    return RecordingEdit::prepareLinear(store, &recorded, ids, midi, recorded.sampleRate, placementOffsetSamples, &staged, edgeFades);
}
namespace {
// Existing lanes are considered in visible order, once per capture. A lane
// whose native extent cannot prove it is wholly before the pass is not reused.
struct ReusableLane {
    std::int64_t id=0,tickEnd=0,nanoEnd=0;
    bool valid=true,hasTicks=false,hasNanos=false,used=false;
};
ReusableLane inspectReusableLane(SQLite::Database& db,std::int64_t id,std::int64_t track) {
    ReusableLane lane;lane.id=id;
    SQLite::Statement clips(db,"SELECT track_id,time_base,pos_ticks,length_ticks,pos_ns,length_ns FROM clips WHERE lane_id=?");
    clips.bind(1,id);
    while(clips.executeStep()) {
        if(!clips.getColumn(0).isInteger() || clips.getColumn(0).getInt64()!=track || !clips.getColumn(1).isInteger()) {
            lane.valid=false;return lane;
        }
        const auto base=clips.getColumn(1).getInt64();
        if(base!=0 && base!=1){lane.valid=false;return lane;}
        const int position=base==0?2:4,length=position+1;
        if(!clips.getColumn(position).isInteger() || !clips.getColumn(length).isInteger()) {lane.valid=false;return lane;}
        const auto begin=clips.getColumn(position).getInt64(),count=clips.getColumn(length).getInt64();
        if(begin<0 || count<0 || begin>std::numeric_limits<std::int64_t>::max()-count) {lane.valid=false;return lane;}
        const auto end=edit::addTime(begin,count);
        if(base==0){lane.hasTicks=true;lane.tickEnd=std::max(lane.tickEnd,end);}
        else {lane.hasNanos=true;lane.nanoEnd=std::max(lane.nanoEnd,end);}
    }
    return lane;
}
std::optional<std::int64_t> captureStartNanos(std::int64_t sample,std::uint32_t rate) {
    // The clip's tick placement round-trips to this sample. Use the original
    // sample clock for physical extents, whose exact boundary can lie between ticks.
    constexpr std::int64_t billion=1000000000;
    const auto seconds=sample/rate,remainder=sample%rate;
    const auto fraction=remainder*billion/rate;
    if(seconds>(std::numeric_limits<std::int64_t>::max()-fraction)/billion)return {};
    return seconds*billion+fraction;
}
std::optional<std::int64_t> takeReusableLane(std::vector<ReusableLane>& lanes,
    std::int64_t tick,std::optional<std::int64_t> nanos) {
    for(auto& lane:lanes) {
        if(lane.used || !lane.valid || (lane.hasTicks && lane.tickEnd>tick) ||
            (lane.hasNanos && (!nanos || lane.nanoEnd>*nanos)))continue;
        lane.used=true;return lane.id;
    }
    return {};
}
// Both packets are complete changes from the same unchanged read snapshot.
// Derive a sequential native splice, without applying anything while preparing.
Payload passDelta(const Payload& previous,const Payload& next) {
    using Key=std::pair<std::string,std::string>;
    std::map<Key,std::pair<const Payload*,const Payload*>> rows;
    for(const auto& change:previous)rows[{change.at("table").get<std::string>(),change.at("id").dump()}].first=&change;
    for(const auto& change:next)rows[{change.at("table").get<std::string>(),change.at("id").dump()}].second=&change;
    Payload result=Payload::array();
    for(const auto& [key,sides]:rows) {
        (void)key;const auto* old=sides.first;const auto* now=sides.second;
        if(old && now && old->at("before")!=now->at("before"))throw std::runtime_error("recording placement snapshots differ");
        const auto& before=old?old->at("after"):now->at("before");
        const auto& after=now?now->at("after"):old->at("before");
        if(before==after)continue;
        const auto& identity=now?*now:*old;
        result.push_back({{"table",identity.at("table")},{"id",identity.at("id")},{"before",before},{"after",after}});
    }
    return result;
}
void replaceRecordedSpan(std::vector<RecordedPiece>& pieces,RecordedPiece incoming,clip_edit::CopyIds& ids) {
    std::vector<RecordedPiece> after;
    for(const auto& piece:pieces) {
        if(piece.end<=incoming.begin || piece.begin>=incoming.end){after.push_back(piece);continue;}
        if(piece.begin<incoming.begin){auto left=piece;left.end=incoming.begin;after.push_back(std::move(left));}
        if(piece.end>incoming.end) {
            auto right=piece;right.source+=static_cast<std::uint64_t>(incoming.end-piece.begin);right.begin=incoming.end;
            if(piece.begin<incoming.begin)right.id=ids.next("clips");
            after.push_back(std::move(right));
        }
    }
    after.push_back(std::move(incoming));pieces=std::move(after);
}
}
RecordingEdit prepareLoopCommit(Store& store,const engine::AudioRecordingResult& recorded,
    std::span<const LoopTrackIds> ids,std::span<const std::optional<Payload>> selections,
    std::span<const MidiLoopOverdubPass> midi,bool edgeFades) {
    RecordingEdit result;
    try {
        if(audio::onAudioThread)throw std::runtime_error("prepare recording off callback");
        if(store.readOnly())throw std::runtime_error("project is read-only");
        Read read(store.db());const auto& loop=recorded.loopSpec();const auto passes=recorded.passes();
        if(recorded.sampleRate<8000 || recorded.sampleRate>768000 || !loop || passes.empty() || passes.size()>loop->maxPasses || loop->beginSample<0 || loop->endSample<=loop->beginSample ||
           ids.empty() || ids.size()!=recorded.tracks.size() || (!selections.empty() && selections.size()!=passes.size()))
            throw std::runtime_error("loop recording needs its complete pass log, target ids and optional per-pass selection");
        std::uint64_t consumed=0;
        for(std::size_t pass=0;pass<passes.size();++pass) {
            const auto& p=passes[pass];
            if(p.frames==0 || p.sourceStartFrame!=consumed || consumed>recorded.frames || p.frames>recorded.frames-consumed ||
               p.timelineStartSample<0 || p.timelineEndSample<=p.timelineStartSample || p.timelineEndSample>loop->endSample ||
               static_cast<std::uint64_t>(p.timelineEndSample-p.timelineStartSample)!=p.frames ||
               (pass==0?p.timelineStartSample!=recorded.startSample:
                   (p.timelineStartSample!=loop->beginSample || passes[pass-1].timelineEndSample!=loop->endSample)))
                throw std::runtime_error("loop pass log is not a contiguous capture with exact wrapped intervals");
            consumed+=p.frames;
        }
        if(consumed!=recorded.frames || recorded.frames>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            throw std::runtime_error("loop pass log does not cover its complete source");
        clip_edit::CopyIds allocated(store.db());
        std::set<std::int64_t> lanes,clips;
        std::vector<ClipIds> sources;std::vector<std::int64_t> trackIds;
        std::vector<std::size_t> sourceIndices;
        std::vector<std::vector<std::int64_t>> laneOrders(ids.size());
        std::vector<std::vector<ReusableLane>> reusable(ids.size());
        std::vector<std::size_t> newLaneCounts(ids.size());
        std::vector<std::string> trackNames(ids.size());
        std::map<std::int64_t,std::size_t> trackIndexById;
        std::set<std::int64_t> archivedOriginals;
        std::map<std::int64_t,std::int64_t> previousTakeLanes;
        for(std::size_t track=0;track<ids.size();++track) {
            const auto& wanted=ids[track];const auto trackId=recorded.tracks[track].trackId;
            if(wanted.passes.size()!=passes.size() || !trackIndexById.emplace(trackId,track).second)
                throw std::runtime_error("loop materialization needs distinct targets and one fallback lane/new clip per pass");
            for(const auto& pass:wanted.passes) {
                if(pass.lane<=0 || pass.clip<=0 || !lanes.insert(pass.lane).second || !clips.insert(pass.clip).second ||
                   edit::row(store.db(),"lanes",pass.lane) || edit::row(store.db(),"clips",pass.clip))
                    throw std::runtime_error("loop materialization needs unoccupied distinct positive lane and clip ids");
                allocated.reserve("clips",pass.clip);
                allocated.reserve("lanes",pass.lane);
            }
            sources.push_back({wanted.passes.front().clip,wanted.media,{},wanted.trackName});
            const auto offset=recorded.tracks[track].placementOffsetSamples.value_or(recorded.placementOffsetSamples);
            if(std::none_of(passes.begin(),passes.end(),[&](const auto& pass) {
                return engine::loopPassPlacement(pass,recorded.frames,offset).has_value();
            }))continue;
            sourceIndices.push_back(track);
            trackIds.push_back(trackId);
            SQLite::Statement existing(store.db(),"SELECT id,muted FROM lanes WHERE track_id=? AND kind='take' ORDER BY ord,id");
            existing.bind(1,trackId);
            while(existing.executeStep()) {
                const auto id=existing.getColumn(0).getInt64();
                laneOrders[track].push_back(id);
                if (existing.getColumn(1).getInt() == 0)
                    reusable[track].push_back(inspectReusableLane(store.db(),id,trackId));
            }
        }
        // Legacy direct recorder callers use the playback convention even
        // when the first authored tempo event occurs after song start.
        const auto authoredTempo=tempoOf(store, false);
        if(loop->tempo && loop->tempo->events!=authoredTempo.events)
            throw std::runtime_error("the project tempo changed after the loop recording started");
        const auto& tempo=loop->tempo ? *loop->tempo : authoredTempo;
        const edit::TimeMap placementClock(tempo);
        for(const auto& pass:midi)for(const auto& take:pass.takes)
            if(trackIndexById.contains(take.track))throw std::runtime_error("a loop track cannot record audio and MIDI in the same take");
        result.audioOutsidePunch=sourceIndices.size()!=ids.size();
        if(sourceIndices.empty()) {
            if(!midi.empty()) {
                auto midiOnly=prepareMidiLoopOverdub(store,midi,recorded.sampleRate);
                if(!midiOnly.ok || !midiOnly.requests.empty()) {
                    if(midiOnly.ok && !recorded.recordingId().empty())
                        midiOnly.attachMidiRecovery(recorded.recordingId(),recorded.recoveryProjectUuid(),{},{},recorded.recovered());
                    midiOnly.audioOutsidePunch=true;
                    return midiOnly;
                }
            }
            throw std::runtime_error("the take ended before its latency-corrected start");
        }
        auto sourceEdits=RecordingEdit::prepareSources(store,recorded,sources,result,sourceIndices);
        std::vector<std::int64_t> mediaByTrack(ids.size());
        std::map<std::int64_t,OpRequest> mediaEdits;
        for(std::size_t ordinal=0;ordinal<sourceEdits.size();++ordinal) {
            auto& source=sourceEdits[ordinal];
            mediaByTrack[sourceIndices[ordinal]]=source.mediaId;
            trackNames[sourceIndices[ordinal]]=std::move(source.trackName);
            if(source.mediaEdit)mediaEdits.emplace(source.mediaId,std::move(*source.mediaEdit));
        }
        auto midiGroups=prepareMidiLoopPasses(store,midi,allocated,result.midiLandings,std::move(clips));
        const auto appendMidi=[&](std::size_t pass) {
            if(pass>=midiGroups.size())return;
            auto& group=midiGroups[pass];
            result.requests.insert(result.requests.end(),std::make_move_iterator(group.begin()),std::make_move_iterator(group.end()));
        };
        std::vector<std::vector<RecordedPiece>> main(ids.size());Payload previous=Payload::array();
        edit_plan::Options placement{static_cast<double>(recorded.sampleRate),{}};
        placement.policy.automationFollowsClips=false; // Audio recording does not rewrite authored automation.
        placement.policy.edgeFades=edgeFades; // the clips a pass cuts, in its own Undo
        for(std::size_t pass=0;pass<passes.size();++pass) {
            // Each track's pass as it was heard: the round-trip correction reads the file later.
            std::vector<std::optional<engine::RecordedPass>> heard(ids.size());
            for(const auto track:sourceIndices) {
                const auto offset=recorded.tracks[track].placementOffsetSamples.value_or(recorded.placementOffsetSamples);
                heard[track]=engine::loopPassPlacement(passes[pass],recorded.frames,offset);
            }
            // A last pass shorter than the correction holds nothing that was heard in it.
            if(std::none_of(heard.begin(),heard.end(),[](const auto& item){return item.has_value();})) {
                if(pass<midiGroups.size() && !midiGroups[pass].empty()) {
                    const auto groupStart=result.requests.size();
                    appendMidi(pass);
                    if(!selections.empty())result.requests[groupStart].selBefore=selections[pass];
                    result.groupEnds_.push_back(result.requests.size());
                }
                continue;
            }
            const auto groupStart=result.requests.size();
            edit_plan::detail::PlacementBatch batch;
            edit_plan::PlacementSpan bounds{std::numeric_limits<std::int64_t>::max(),0};
            for(const auto track:sourceIndices) {
                const auto trackId=recorded.tracks[track].trackId;
                if(const auto& captured=heard[track]) {
                    if(auto media=mediaEdits.extract(mediaByTrack[track]);!media.empty())
                        result.requests.push_back(std::move(media.mapped()));
                    const auto& wanted=ids[track].passes[pass];
                    const auto startTick=tempo.secondsToTicks(static_cast<double>(captured->timelineStartSample)/recorded.sampleRate);
                    const auto startNanos=captureStartNanos(captured->timelineStartSample,recorded.sampleRate);
                    const auto& name=wanted.name.empty()?trackNames[track]:wanted.name;
                    const auto reused=takeReusableLane(reusable[track],startTick,startNanos);
                    const auto laneId=reused.value_or(wanted.lane);
                    if(!reused) {
                        result.requests.push_back(createTakeLane(store,laneId,trackId));
                        auto& lanesInOrder=laneOrders[track];auto& created=newLaneCounts[track];
                        lanesInOrder.insert(lanesInOrder.begin()+static_cast<std::ptrdiff_t>(created),laneId);
                        if(created!=0) {
                            OpRequest order;order.opType="lane.reorder";
                            order.payload={{"track",trackId},{"lanes",lanesInOrder}};
                            result.requests.push_back(std::move(order));
                        }
                        ++created;
                    }
                    RecordedPiece take{wanted.clip,captured->timelineStartSample,captured->timelineEndSample,captured->sourceStartFrame,name};
                    edit::RowEdits takeRows(store.db());
                    auto takeImage=recordedImage(store,tempo,take,trackId,mediaByTrack[track],recorded.sampleRate,laneId);
                    if(edgeFades)edit_plan::detail::writeEdgeFades(takeImage,true,true,placementClock);
                    clip_edit::createImage(takeRows,takeImage);
                    OpRequest clip;clip.opType="clip.duplicate";clip.payload={{"id",wanted.clip},{"changes",takeRows.changes()}};
                    clip.targetKind="clip";clip.targetId=wanted.clip;result.requests.push_back(std::move(clip));
                    take.id=allocated.next("clips");replaceRecordedSpan(main[track],std::move(take),allocated);
                }
                // Incoming images replace only the corrected ranges on this track.
                for(const auto& piece:main[track]) {
                    auto image=recordedImage(store,tempo,piece,trackId,mediaByTrack[track],recorded.sampleRate);
                    if(edgeFades)edit_plan::detail::writeEdgeFades(image,true,true,placementClock);
                    const auto& row=image.at("row");
                    const bool musical=row.at("time_base")==0;
                    const auto begin=detail::signedInteger(row.at(musical?"pos_ticks":"pos_ns"));
                    const auto end=edit::addTime(begin,detail::signedInteger(row.at(musical?"length_ticks":"length_ns")));
                    bounds.begin=std::min(bounds.begin,musical?placementClock.nanos(begin):begin);
                    bounds.end=std::max(bounds.end,musical?placementClock.nanos(end):end);
                    batch.incoming.push_back(std::move(image));
                }
            }
            auto scope=edit_plan::materialScope(trackIds,edit_plan::PlacementClock::Nanoseconds,bounds);
            scope.domains=edit_plan::Domains::Clips;
            auto prepared=edit_plan::detail::prepareCaptured(store,scope,std::move(batch),placement,allocated,"Record",&placementClock);
            if(!prepared.ok)throw std::runtime_error(prepared.error);
            const auto changes=edit_plan::describe(prepared);
            if(!changes.ok)throw std::runtime_error(changes.error);
            Payload cumulative=Payload::array();
            for(const auto& request:prepared.requests) {
                if(request.opType!="arranger.splice" || request.payload.contains("loop"))throw std::runtime_error("unexpected recording placement operation");
                for(const auto& change:request.payload.at("changes"))cumulative.push_back(change);
            }
            auto delta=passDelta(previous,cumulative);
            if(delta.empty())throw std::runtime_error("recorded pass has no audible placement");
            OpRequest splice;splice.opType="arranger.splice";splice.payload={{"id",0},{"changes",std::move(delta)}};
            result.requests.push_back(std::move(splice));previous=std::move(cumulative);
            // Placement is cumulative. Archive each original in the first pass
            // that displaces it, so undoing that pass also removes its copy.
            OpContext archiveContext{store,store.db()};
            edit::RowEdits archived(store.db());
            bool archivedAny=false;
            for(const auto& effect:changes.effects) {
                if(!effect.before || effect.before->lane.lane)continue;
                if(!archivedOriginals.insert(effect.before->id).second)continue;
                const auto trackId=effect.before->lane.track;
                auto original=clip_edit::captureImage(archiveContext,effect.before->id);
                const auto& row=original.at("row");
                const bool alias=!row.at("alias_of").is_null();
                if(alias && (row.at("kind")!="audio" || original.at("children").at("audio_clips").empty()))
                    continue;
                auto [lane,inserted]=previousTakeLanes.try_emplace(trackId,0);
                if(inserted) {
                    lane->second=allocated.next("lanes");
                    result.requests.push_back(createTakeLane(store,lane->second,trackId,"Previous Take"));
                    const auto trackIndex=trackIndexById.at(trackId);
                    auto& lanesInOrder=laneOrders[trackIndex];
                    const auto created=newLaneCounts[trackIndex];
                    lanesInOrder.insert(lanesInOrder.begin()+static_cast<std::ptrdiff_t>(created),lane->second);
                    if(created!=0) {
                        OpRequest order;order.opType="lane.reorder";
                        order.payload={{"track",trackId},{"lanes",lanesInOrder}};
                        result.requests.push_back(std::move(order));
                    }
                }
                auto copy=clip_edit::cloneImage(original,allocated.next("clips"),allocated);
                copy.at("row")["lane_id"]=lane->second;
                if(alias)copy.at("row")["alias_of"]=nullptr;
                clip_edit::createImage(archived,copy);
                archivedAny=true;
            }
            if(archivedAny)result.requests.push_back(recordingRows(archived,0,"Record"));
            appendMidi(pass);
            for(auto index=groupStart;index<result.requests.size();++index)result.requests[index].label="Record";
            if(!selections.empty())result.requests[groupStart].selBefore=selections[pass];
            result.groupEnds_.push_back(result.requests.size());
        }
        for(std::size_t pass=passes.size();pass<midiGroups.size();++pass)if(!midiGroups[pass].empty()) {
            appendMidi(pass);
            result.groupEnds_.push_back(result.requests.size());
        }
        result.ok=true;
    }catch(const std::exception& exception){result.error=exception.what();result.requests.clear();result.groupEnds_.clear();result.midiLandings.clear();}
    return result;
}

RecordingEdit prepareMidiLoopOverdub(Store& store,std::span<const MidiLoopOverdubPass> passes,double sampleRate) {
    RecordingEdit result;
    try {
        if(store.readOnly() || audio::onAudioThread)throw std::runtime_error("MIDI recording requires a writable owner");
        if(passes.empty() || !std::isfinite(sampleRate) || sampleRate<8000 || sampleRate>768000)
            throw std::runtime_error("MIDI loop recording needs passes at the active sample rate");
        Read read(store.db());
        result.sourceProject=identity(store);
        result.owner_=&store;
        result.client_=store.clientId();
        result.options.expectHead.emplace(OpJournal(store).headSeq());
        result.files_=std::make_shared<RecordingEdit::Files>();
        clip_edit::CopyIds ids(store.db());
        auto groups=prepareMidiLoopPasses(store,passes,ids,result.midiLandings);
        for(auto& group:groups)if(!group.empty()) {
            result.requests.insert(result.requests.end(),std::make_move_iterator(group.begin()),std::make_move_iterator(group.end()));
            result.groupEnds_.push_back(result.requests.size());
        }
        result.ok=true;
    } catch(const std::exception& error) {
        result={};
        result.error=error.what();
    }
    return result;
}

RecordingEdit prepareMidiLoopCommit(Store& store,const MidiLoopPlacement& placement,std::span<const MidiTakePass> passes) {
    RecordingEdit result;
    try {
        if(store.readOnly() || audio::onAudioThread)throw std::runtime_error("MIDI recording requires a writable owner");
        if(placement.start<0 || placement.length<=0 ||
           placement.start>std::numeric_limits<std::int64_t>::max()-placement.length ||
           placement.mainClip<=0 || placement.mainStream<=0 || passes.empty())
            throw std::runtime_error("invalid MIDI loop placement");
        Read read(store.db());
        SQLite::Statement track(store.db(),"SELECT kind,locked,name FROM tracks WHERE id=?");
        track.bind(1,placement.track);
        if(!track.executeStep() || track.getColumn(1).getInt()!=0 ||
           (track.getColumn(0).getString()!="midi" && track.getColumn(0).getString()!="instrument"))
            throw std::runtime_error("MIDI recording target is missing, locked or not a MIDI track");
        const auto main=notes::captureNotesForNewClip(store,placement.mainClip,placement.mainStream);
        if(!main.ok)throw std::runtime_error(main.error);
        result.sourceProject=identity(store);
        result.owner_=&store;
        result.client_=store.clientId();
        result.options.expectHead.emplace(OpJournal(store).headSeq());
        result.files_=std::make_shared<RecordingEdit::Files>(); // a MIDI take has no published media assets
        std::vector<std::int64_t> lanes;
        SQLite::Statement existing(store.db(),"SELECT id FROM lanes WHERE track_id=? AND kind='take' ORDER BY ord,id");
        existing.bind(1,placement.track);
        while(existing.executeStep())lanes.push_back(existing.getColumn(0).getInt64());
        std::set<std::int64_t> clipIds{placement.mainClip},streamIds{placement.mainStream},laneIds;
        const auto append=[&](OpRequest request) {
            request.label="Record MIDI";
            result.requests.push_back(std::move(request));
        };
        const auto newClip=[&](std::int64_t clip,std::int64_t length,const std::string& name) {
            OpRequest request;request.opType="clip.create";request.targetKind="clip";request.targetId=clip;
            request.payload={{"id",clip},{"track",placement.track},{"kind","midi"},{"name",name},
                             {"pos",placement.start},{"length",length}};
            append(std::move(request));
        };
        const auto writeNotes=[&](const notes::Snapshot& snapshot,std::span<const notes::NoteValues> input,
                                  std::int64_t length,bool closeAtEnd) {
            notes::Diff diff;diff.added.reserve(input.size());
            std::string error;
            for(auto note:input) {
                if(note.start<0 || note.start>=length || note.duration<=0)
                    throw std::runtime_error("MIDI recorded note starts outside its pass");
                if(closeAtEnd && note.duration>length-note.start) {
                    note.duration=length-note.start;
                    note.releaseVelocity=0;
                }
                auto record=notes::makeRecord(note,{},error);
                if(!record)throw std::runtime_error(error);
                diff.added.push_back(std::move(*record));
            }
            auto edit=notes::prepareDiff(snapshot,diff);
            if(!edit.ok)throw std::runtime_error(edit.error);
            for(auto& request:edit.requests)append(std::move(request));
        };
        const auto name=placement.name.empty()?track.getColumn(2).getString():placement.name;
        for(std::size_t index=0;index<passes.size();++index) {
            const auto& pass=passes[index];
            if(pass.length<=0 || pass.length>placement.length ||
               (index+1<passes.size() && pass.length!=placement.length) ||
               pass.take.lane<=0 || pass.take.clip<=0 || pass.stream<=0 ||
               !laneIds.insert(pass.take.lane).second || !clipIds.insert(pass.take.clip).second ||
               !streamIds.insert(pass.stream).second || edit::row(store.db(),"lanes",pass.take.lane))
                throw std::runtime_error("invalid MIDI take length or occupied identity");
            const auto take=notes::captureNotesForNewClip(store,pass.take.clip,pass.stream);
            if(!take.ok)throw std::runtime_error(take.error);
            append(createTakeLane(store,pass.take.lane,placement.track));
            lanes.insert(lanes.begin()+static_cast<std::ptrdiff_t>(index),pass.take.lane);
            if(index!=0) {
                OpRequest order;order.opType="lane.reorder";
                order.payload={{"track",placement.track},{"lanes",lanes}};
                append(std::move(order));
            }
            newClip(pass.take.clip,pass.length,pass.take.name.empty()?name:pass.take.name);
            OpRequest lane;lane.opType="clip.setLane";lane.targetKind="clip";lane.targetId=pass.take.clip;
            lane.payload={{"id",pass.take.clip},{"lane",pass.take.lane}};
            append(std::move(lane));
            writeNotes(take,pass.takeNotes,pass.length,true);
            if(index!=0) {
                // Only replace this capture's previous main image. Keeping the
                // same identity gives each pass an exact previous-image Undo.
                OpRequest previous;previous.opType="clip.delete";previous.targetKind="clip";previous.targetId=placement.mainClip;
                previous.payload={{"id",placement.mainClip}};
                append(std::move(previous));
            }
            newClip(placement.mainClip,placement.length,name);
            writeNotes(main,pass.mainNotes,placement.length,false);
            result.groupEnds_.push_back(result.requests.size());
        }
        result.ok=true;
    } catch(const std::exception& error) {
        result={};
        result.error=error.what();
    }
    return result;
}

notes::PreparedDiff prepareRecordQuantize(Store& store,std::int64_t clip,const notes::Diff& diff) {
    if(!diff.added.empty() || !diff.removed.empty()) {
        notes::PreparedDiff refused;refused.error="Record Quantize changes existing notes";
        return refused;
    }
    auto edit=notes::prepareDiff(notes::captureNotes(store,clip),diff);
    for(auto& request:edit.requests)request.label="Record Quantize";
    return edit;
}

bool publishStagedTake(RecordingEdit& edit,std::stop_token stop) {
    const auto files = edit.files_;
    if (!edit.ok || !files || !files->stagedTake || files->publications || files->committed || audio::onAudioThread) {
        edit.error = "recording media has no unpublished staging";
        return false;
    }
    try {
        auto rollback = std::make_shared<media::detail::PublishedRollback>();
        rollback->files.reserve(files->assets.size());
        files->publications = rollback;
        requireRecordingFolder(files->stagedTake->folder);
        const auto projectFolder = files->stagedTake->folder.parent_path().parent_path();
        for (auto& asset : files->assets) {
            if (stop.stop_requested()) throw std::runtime_error("recording publication cancelled");
            if (fileStamp(asset.source) != asset.sourceProof)
                throw std::runtime_error("recorded file changed after staging");
            if (asset.target.empty()) continue;
            if (asset.previousMedia) {
                if (const auto existing = verifiedOwnedRecording(files->stagedTake->folder, *asset.previousMedia, stop)) {
                    bindPublishedRecording(edit.requests, asset.mediaId, existing->first, projectFolder, true);
                    asset.target = existing->first;
                    asset.publishedProof = existing->second;
                    asset.reusedOwned = true;
                    continue;
                }
                if (stop.stop_requested()) throw std::runtime_error("recording publication cancelled");
            }
            if (fileStamp(asset.staged) != asset.stageProof)
                throw std::runtime_error("recording publication staging changed");
            rollback->files.push_back({asset.target, {}, {}});
            auto publishHooks = edit.publicationHooks;
            publishHooks.digest = asset.hash;
            const auto published = media::publishFile(asset.staged, asset.target, publishHooks,
                                                      media::PublishPolicy::AtomicOnly);
            if (published.status == media::PublishStatus::published) {
                rollback->files.back().identity = published.identity;
                rollback->files.back().digest = published.digest;
                const auto proof = fileStamp(asset.target);
                // Renaming the closed stage can legitimately update ctime.
                if (published.identity != proof.identity || !asset.stageProof ||
                    proof.identity != asset.stageProof->identity || proof.size != asset.stageProof->size ||
                    proof.modified != asset.stageProof->modified)
                    throw std::runtime_error("recording publication changed during rename");
                asset.publishedProof = proof;
                continue;
            }
            rollback->files.pop_back();
            if (published.status == media::PublishStatus::exists && fs::is_regular_file(fs::symlink_status(asset.target))) {
                const auto proof = fileStamp(asset.target);
                const auto existing = media::blake3File(asset.target, stop);
                if (existing && existing.hex == asset.hash && fileStamp(asset.target) == proof) {
                    asset.publishedProof = proof;
                    continue;
                }
            }
            throw std::runtime_error("Cannot publish recorded audio " + media::pathUtf8(asset.target) + ": " +
                (published.status == media::PublishStatus::exists ? "destination contains different content" : published.error));
        }
        return true;
    } catch (const std::exception& failure) {
        edit.ok = false;
        edit.error = failure.what();
        if (files->publications) {
            const auto warning = files->publications->rollback();
            if (!warning.empty()) edit.error += "\n" + warning;
        }
        return false;
    }
}

StagedRefresh refreshStagedCommit(Store& store,const StagedTake& staged,RecordingEdit& edit,std::span<const ClipIds> ids,
                                  std::int64_t placementOffsetSamples) {
    return refreshStagedCommit(store, staged, edit, ids, {}, placementOffsetSamples);
}

StagedRefresh refreshStagedCommit(Store& store,const StagedTake& staged,RecordingEdit& edit,std::span<const ClipIds> ids,
                                  std::span<const MidiLinearTake> midi,std::int64_t placementOffsetSamples,bool edgeFades) {
    const auto published = edit.files_;
    if (!edit.ok || !published || !published->stagedTake || !published->publications || published->committed)
        return StagedRefresh::refused;
    const auto refuse = [&](StagedRefresh status, std::string error) {
        edit.ok = false;
        edit.error = std::move(error);
        const auto warning = published->publications->rollback();
        if (!warning.empty()) edit.error += "\n" + warning;
        return status;
    };
    try {
        if (edit.owner_ != &store || edit.client_ != store.clientId() || identity(store) != edit.sourceProject)
            throw std::runtime_error("recording project changed during publication");
        if (edit.options.expectHead && *edit.options.expectHead == OpJournal(store).headSeq()) return StagedRefresh::ready;
        if (published->slotPlacement)
            return refuse(StagedRefresh::refused, "Session slot recording needs fresh preparation after a project edit during publication");
        auto current = prepareStagedCommit(store, staged, ids, midi, placementOffsetSamples, edgeFades);
        if (!current.ok) {
            edit.audioOutsidePunch = current.audioOutsidePunch;
            throw std::runtime_error(current.error);
        }
        const auto replacement = current.files_;
        const auto projectFolder = media::projectFolder(store);
        if (published->assets.size() != replacement->assets.size())
            return refuse(StagedRefresh::restage, "recording media binding changed during publication");
        for (std::size_t index = 0; index < published->assets.size(); ++index) {
            const auto& a = published->assets[index];
            auto& b = replacement->assets[index];
            if (a.source != b.source)
                return refuse(StagedRefresh::restage, "recording track placement changed during publication");
            if (a.hash != b.hash || a.sourceProof != b.sourceProof)
                return refuse(StagedRefresh::refused, "recording source changed during publication");
            if (a.mediaId != b.mediaId || a.previousMedia != b.previousMedia)
                return refuse(StagedRefresh::restage, "recording media binding changed during publication");
            // Numbering scans now see the WAV just published. Preserve its
            // proven name when the rebased edit still binds the same media.
            if (a.target != b.target || a.reusedOwned)
                bindPublishedRecording(current.requests, b.mediaId, a.target, projectFolder, a.reusedOwned);
            b.target = a.target;
            b.publishedProof = a.publishedProof;
            b.reusedOwned = a.reusedOwned;
        }
        replacement->keepPrivate = replacement->keepPrivate || published->keepPrivate;
        replacement->publications = published->publications;
        current.options.beforeCommit = std::move(edit.options.beforeCommit);
        edit = std::move(current);
        return StagedRefresh::ready;
    } catch (const std::exception& failure) {
        return refuse(StagedRefresh::refused, failure.what());
    }
}

std::string cleanupStagedTake(RecordingEdit& edit) {
    const auto files = edit.files_;
    if (!files || !files->stagedTake || !files->committed || audio::onAudioThread)
        return {};
    const auto folder = media::pathUtf8(files->source.directory().filename());
    const auto warning = files->keepPrivate ? std::error_code{} : files->source.discard();
    files->stagedTake.reset();
    if (warning)
        return "Private recording files could not be removed (" + warning.message() + ") and remain in " + folder + ".";
    return {};
}

notes::PreparedDiff prepareRecordQuantize(Store& store, std::span<const MidiRecordQuantize> targets) {
    notes::PreparedDiff batch;
    try {
        Read read(store.db());
        for (const auto& target : targets) {
            if (target.noteIds.empty() || target.grids.grid == 0)
                continue;
            if (target.grids.grid < 0 || target.grids.alternate < 0 || target.length <= 0 || target.sourceStart < 0 || target.timelineStart < 0 ||
                target.sourceStart > std::numeric_limits<std::int64_t>::max() - target.length ||
                target.timelineStart > std::numeric_limits<std::int64_t>::max() - target.length)
                throw std::runtime_error("invalid recorded note window");

            const auto snapshot = notes::captureNotes(store, target.clip);
            if (!snapshot.ok)
                throw std::runtime_error(snapshot.error);
            std::set<std::uint64_t> remaining(target.noteIds.begin(), target.noteIds.end());
            notes::Diff diff;
            std::string error;
            for (const auto& record : snapshot.records()) {
                auto note = notes::values(record, error);
                if (!note)
                    throw std::runtime_error(error);
                if (remaining.erase(note->id) == 0)
                    continue;
                if (note->start < target.sourceStart)
                    throw std::runtime_error("record quantize note lies outside its take");
                const auto offset = note->start - target.sourceStart;
                if (offset >= target.length || note->duration > target.length - offset)
                    throw std::runtime_error("record quantize note lies outside its take");
                const auto move = recordQuantizeMove(target.timelineStart + offset, offset,
                                                     target.length - offset - note->duration, target.grids);
                if (!move || *move == 0)
                    continue;
                note->start += *move;
                auto changed = notes::withValues(record, *note, error);
                if (!changed)
                    throw std::runtime_error(error);
                diff.changed.push_back({record, std::move(*changed)});
            }
            if (!remaining.empty())
                throw std::runtime_error("a recorded note disappeared before record quantize");
            auto prepared = notes::prepareDiff(snapshot, diff);
            if (!prepared.ok)
                throw std::runtime_error(prepared.error);
            batch.sourceFile = std::move(prepared.sourceFile);
            batch.options = std::move(prepared.options);
            for (auto& request : prepared.requests) {
                request.label = "Record Quantize";
                batch.requests.push_back(std::move(request));
            }
            for (auto& change : prepared.effects.changed)
                batch.effects.changed.push_back(std::move(change));
        }
        batch.ok = true;
    } catch (const std::exception& exception) {
        batch = {};
        batch.error = exception.what();
    }
    return batch;
}

void RecordingEdit::attachMidiRecovery(std::string recordingId, std::string projectUuid,
                                       std::filesystem::path directory,
                                       std::shared_ptr<media::ProjectFileLease> ownership,
                                       bool recovered, bool midiOnlyReceipt) {
    if (!files_)
        files_ = std::make_shared<RecordingEdit::Files>();
    files_->midiRecordingId = std::move(recordingId);
    files_->midiProjectUuid = std::move(projectUuid);
    files_->midiDirectory = std::move(directory);
    files_->midiOwnership = std::move(ownership);
    files_->midiRecovered = recovered;
    files_->midiOnlyReceipt = midiOnlyReceipt;
}

CommitResult commit(Store& store,RecordingEdit& edit,Actor actor) {
    CommitResult refused;
    if(!edit.ok){refused.error=edit.error;return refused;}
    if(audio::onAudioThread || edit.owner_!=&store || edit.client_!=store.clientId()) {
        refused.error="recording edit belongs to another open document or callback";return refused;
    }
    try {if(identity(store)!=edit.sourceProject){refused.error="recording belongs to a different project";return refused;}}
    catch(const std::exception& exception){refused.error=exception.what();return refused;}
    const auto files=edit.files_;
    if(!files || files->committed){refused.error="recording edit is absent or already committed";return refused;}
    if (files->stagedTake && !files->publications) {refused.error="recording media was not published";return refused;}
    auto rollback=files->publications ? files->publications : std::make_shared<media::detail::PublishedRollback>();
    rollback->files.reserve(files->assets.size());
    auto options=edit.options;const auto previous=options.beforeCommit;const auto hooks=edit.publicationHooks;
    options.beforeCommit=[&store,files,previous,rollback,hooks](SQLite::Database& db,std::int64_t transaction,std::string& error) {
        if(previous && !previous(db,transaction,error))return false;
        if(!files->assets.empty() && store.projectFileMoved()){error=kProjectMoved;return false;}
        const bool midiOnly = files->source.recordingId().empty() && files->midiOnlyReceipt;
        const auto& receiptId = !files->source.recordingId().empty() ? files->source.recordingId() : files->midiRecordingId;
        const auto& receiptUuid = !files->source.recordingId().empty() ? files->source.recoveryProjectUuid() : files->midiProjectUuid;
        if(!receiptId.empty()) {
            if(receiptUuid!=projectUuid(db)) {
                error="recording project identity changed";
                return false;
            }
            if(midiOnly && hasReceipt(db,receiptId)) {
                error="recording is already placed";
                return false;
            }
            SQLite::Statement receipt(db,"INSERT OR IGNORE INTO adi_meta(key,value) VALUES(?,?)");
            receipt.bind(1,midiOnly ? midiReceiptKey(receiptId) : receiptKey(receiptId));
            receipt.bind(2,std::to_string(transaction));
            if(receipt.exec()!=1) {
                error="recording is already placed";
                return false;
            }
        }
        if (files->stagedTake) {
            try {
                requireRecordingFolder(files->stagedTake->folder);
                for (const auto& asset : files->assets) {
                    if (fileStamp(asset.source) != asset.sourceProof ||
                        (!asset.target.empty() && fileStamp(asset.target) != asset.publishedProof)) {
                        error = "recorded file changed after publication";
                        return false;
                    }
                }
                return true;
            } catch (const std::exception& failure) {
                error = failure.what();
                return false;
            }
        }
        for(const auto& asset:files->assets) {
            if(!fs::is_regular_file(fs::symlink_status(asset.source))){error="recorded take is no longer a regular file";return false;}
            const auto hash=media::blake3File(asset.source);if(!hash || hash.hex!=asset.hash){error="recorded file changed after capture";return false;}
            if(asset.target.empty())continue;
            if(asset.staged.empty()) {
                if(recordingFileMatches(asset.target,asset.hash))continue;
                error="Existing recorded audio changed after capture: "+media::pathUtf8(asset.target);
                return false;
            }
            const auto stagedHash=media::blake3File(asset.staged);
            if(!stagedHash || stagedHash.hex!=asset.hash){error="recording publication staging changed after capture";return false;}
            rollback->files.push_back({asset.target,{},{}});
            auto publishHooks = hooks;
            publishHooks.digest = asset.hash;
            const auto published = media::publishFile(asset.staged, asset.target, publishHooks,
                                                      media::PublishPolicy::AtomicOnly);
            if(published.status==media::PublishStatus::published) {
                rollback->files.back().identity=published.identity;
                rollback->files.back().digest=published.digest;
                continue;
            }
            rollback->files.pop_back();
            if(published.status==media::PublishStatus::exists && recordingFileMatches(asset.target,asset.hash))continue;
            error="Cannot publish recorded audio "+media::pathUtf8(asset.target)+": "+(published.status==media::PublishStatus::exists?"destination contains different content":published.error);
            return false;
        }
        return true;
    };
    auto requests=edit.requests;for(auto& request:requests)request.actor=actor;
    const bool recoveredCommit = files->source.recovered() || files->midiRecovered;
    auto result=(edit.groupEnds_.empty() || recoveredCommit)?OpJournal(store).commit(requests,options):
        OpJournal(store).commitGrouped(requests,edit.groupEnds_,options);
    if(result.ok) {
        rollback->committed=true;
        files->committed=true;
        try{if(!files->stagedTake && !files->keepPrivate)files->source.discard();}catch(...){/* committed assets remain authoritative */}
        if(!files->midiRecordingId.empty()) {
            if(!files->midiDirectory.empty())
                (void)engine::recording_recovery::discardMidiTake(files->midiRecordingId,files->midiDirectory,files->midiOwnership);
            else if(!files->midiOnlyReceipt)
                engine::recording_recovery::forgetLaunchTake(files->midiRecordingId);
        }
    } else if(auto warning=rollback->rollback();!warning.empty()) {
        if(!result.error.empty())result.error+='\n';
        result.error+=warning;
    }
    return result;
}
}
