// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/render/queue.hpp"
#include "adi/render/flac_writer.hpp"
#include "adi/render/mp3_writer.hpp"
#include "adi/render/admitted_render.hpp"
#include "adi/render/background_budget.hpp"
#include "adi/render/disk_admission.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/render/provisional_delivery.hpp"
#include "adi/audio/aiff_file.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/device_param_ref.hpp"
#include "adi/engine/mixer.hpp"
#include "adi/engine/plan.hpp"
#include "adi/media/checked_publication.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/media/blake3.hpp"
#include "adi/plugin_editor_save.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include <SQLiteCpp/Backup.h>
#include <SQLiteCpp/SQLiteCpp.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <utf8proc.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

namespace adi::render {
namespace fs = std::filesystem;
static_assert(std::is_nothrow_move_assignable_v<Result>);
static_assert(std::is_nothrow_move_assignable_v<std::string>);
// Match the library's pinned STABLE + COMPOSE + CASEFOLD policy. The key is
// only for comparison: neither normalization nor fold expansion renames files.
std::string foldedFileName(std::string_view name) {
    if(name.size()>static_cast<std::size_t>(std::numeric_limits<utf8proc_ssize_t>::max()))
        throw std::runtime_error("export filename is too long to compare");
    utf8proc_uint8_t* data=nullptr;
    const auto flags=static_cast<utf8proc_option_t>(UTF8PROC_STABLE|UTF8PROC_COMPOSE|UTF8PROC_CASEFOLD);
    const auto size=utf8proc_map(reinterpret_cast<const utf8proc_uint8_t*>(name.data()),
        static_cast<utf8proc_ssize_t>(name.size()),&data,flags);
    std::unique_ptr<utf8proc_uint8_t,decltype(&std::free)> owned(data,&std::free);
    if(size<0)throw std::runtime_error("invalid UTF-8 export directory entry");
    return {reinterpret_cast<const char*>(data),static_cast<std::size_t>(size)};
}
namespace {
bool automates(const rows::Model& model, std::string_view kind, std::int64_t id, std::string_view parameter) {
    return std::any_of(model.automationLanes.begin(), model.automationLanes.end(), [&](const auto& lane) {
        return lane.enabled && lane.ownerKind == kind && lane.ownerId == id && lane.paramRef == parameter;
    });
}

bool canUnmute(const rows::Model& model, const rows::Track& track) {
    return !track.muted || automates(model, "track", track.id, "mute");
}

// Walk the same topology as live playback. The bool records whether the
// selected signal includes this track's audio effects, for device reporting.
std::map<std::int64_t, bool> offlineTracks(const rows::Model& model, std::span<const Source> sources,
                                           const ShownArm& armed = {}) {
    const auto plan = engine::planGraph(model);
    struct TapUse { std::size_t track; bool afterEffects; bool throughMute; };
    std::vector<TapUse> pending;
    for (const auto& source : sources) {
        const auto index = source.trackId ? plan.indexOf(source.trackId) : plan.output;
        if (index) pending.push_back({*index, true, source.tap == engine::OfflineTap::PostFader});
    }
    std::map<std::int64_t, const rows::Track*> byId;
    for (const auto& track : model.tracks) byId.emplace(track.id, &track);
    std::map<std::int64_t, const rows::Routing*> sends;
    for (const auto& route : model.routing)
        if (route.kind == "send") sends.emplace(route.id, &route);
    std::vector<std::vector<const engine::PlannedEdge*>> inputs(plan.nodes.size());
    for (const auto& edge : plan.edges)
        if (!edge.feedback) inputs[edge.to].push_back(&edge);
    const auto inFrozenGroup = [&](const rows::Track& track) {
        auto parent = &track;
        for (std::size_t depth = 0; parent->parentId && depth < byId.size(); ++depth) {
            const auto found = byId.find(*parent->parentId);
            if (found == byId.end()) break;
            parent = found->second;
            if (parent->kind == "group" && parent->frozen) return true;
        }
        return false;
    };
    std::set<std::int64_t> hardwareMidiOut;
    for (const auto& route : model.routing) {
        if (route.enabled && route.srcKind == "track" && route.dstKind == "hw_out" &&
            route.kind != "vca" && route.midiOutput)
            hardwareMidiOut.insert(route.srcId);
    }
    std::vector<std::vector<std::size_t>> midiInputs(plan.nodes.size());
    for (const auto& track : model.tracks) {
        if (!track.midiTrackOutput || track.frozen || inFrozenGroup(track) ||
            hardwareMidiOut.contains(track.id))
            continue;
        if (track.kind != "midi" && track.kind != "instrument") continue;
        const auto from = plan.indexOf(track.id);
        const auto to = plan.indexOf(track.midiTrackOutput->destination);
        if (from && to) midiInputs[*to].push_back(*from);
    }
    std::vector<std::vector<std::size_t>> drumReturnInputs(plan.nodes.size());
    if (model.drumRackStorage && !model.deviceChains.empty()) {
        const engine::DeviceLayout layout(model);
        std::vector<std::int64_t> pendingChains;
        std::set<std::int64_t> visited;
        const auto collectSends = [&](std::size_t fromIndex, std::int64_t chainId) {
            for (const auto* device : layout.devices(chainId)) {
                if (!device->isRack) continue;
                if (!device->enabled && !automates(model, "device", device->id, kDeviceActivatorParamRef)) continue;
                const bool isDrum = device->rackKind == "drum";
                const auto chains = layout.rackChains(device->id);
                const auto isReturn = [isDrum](const rows::DeviceChain* chain) {
                    return isDrum && chain->drum && chain->drum->isReturn;
                };
                const bool solo = std::any_of(chains.begin(), chains.end(),
                    [&](const rows::DeviceChain* chain) { return !isReturn(chain) && chain->soloed; });
                const bool soloReturn = std::any_of(chains.begin(), chains.end(),
                    [&](const rows::DeviceChain* chain) { return isReturn(chain) && chain->soloed; });
                for (const auto* child : chains) {
                    const bool groupSolo = isReturn(child) ? soloReturn : solo;
                    if (child->muted || (groupSolo && !child->soloed)) continue;
                    pendingChains.push_back(child->id);
                    if (!isReturn(child)) continue;
                    for (const auto& send : child->drumSends) {
                        if (!send.returnTrack || !(send.gainDb > engine::kSilenceDb)) continue;
                        const auto to = plan.indexOf(*send.returnTrack);
                        if (to && plan.nodes[*to].kind == engine::PlannedKind::Return)
                            drumReturnInputs[*to].push_back(fromIndex);
                    }
                }
            }
        };
        for (std::size_t fromIndex = 0; fromIndex < plan.nodes.size(); ++fromIndex) {
            const auto found = byId.find(plan.nodes[fromIndex].trackId);
            if (found == byId.end() || found->second->frozen || inFrozenGroup(*found->second)) continue;
            for (const auto* chain : layout.trackChains(plan.nodes[fromIndex].trackId))
                pendingChains.push_back(chain->id);
            while (!pendingChains.empty()) {
                const auto chain = pendingChains.back();
                pendingChains.pop_back();
                if (visited.insert(chain).second) collectSends(fromIndex, chain);
            }
        }
    }
    std::map<std::int64_t, bool> tracks;
    while (!pending.empty()) {
        const auto use = pending.back();
        pending.pop_back();
        const auto& track = *byId.at(plan.nodes[use.track].trackId);
        if (use.throughMute && !canUnmute(model, track)) continue;
        if (inFrozenGroup(track)) continue;
        const auto [at, inserted] = tracks.try_emplace(track.id, use.afterEffects);
        if (!inserted && (at->second || !use.afterEffects)) continue;
        at->second = use.afterEffects;
        if (track.kind == "group" && track.frozen) continue; // ingress is baked into its cache
        if (!track.frozen && track.audioInput && track.audioInput->tap == engine::Tap::PluginOutput &&
            (track.monitorMode == 1 || (track.monitorMode == 2 && (armed ? armed(track) : track.recordArmed))))
            if (const auto source = plan.indexOf(track.audioInput->sourceTrack))
                pending.push_back({*source, true, false});
        if (!track.frozen) {
            for (const auto from : midiInputs[use.track])
                pending.push_back({from, true, true});
            for (const auto from : drumReturnInputs[use.track])
                pending.push_back({from, true, true});
        }
        for (const auto* edge : inputs[use.track]) {
            const auto send = sends.find(edge->routingId);
            const bool isSend = edge->kind == "send" && send != sends.end();
            if (isSend && (!send->second->enabled ||
                (!(send->second->gainDb > engine::kSilenceDb) && !automates(model, "routing", edge->routingId, "gain_db"))))
                continue;
            const bool strip = edge->tap == engine::Tap::Tail || edge->tap == engine::Tap::PostFader ||
                               edge->tap == engine::Tap::PostMixer;
            pending.push_back({edge->from, edge->tap != engine::Tap::PreFx,
                               strip || (isSend && edge->tap == engine::Tap::PostFx)});
        }
    }
    return tracks;
}

// A track whose live input would reach the file. A MIDI or instrument track counts only on Monitor In,
// where playback hears its input and not its clips. On Auto its clips play, armed or not, and offline
// no live notes arrive, so the render goes on (SC-677). An audio track on Auto counts when armed as its
// Arm button shows it (SC-691).
bool inputMonitor(const rows::Track& track, bool armed) {
    if (track.audioInput && track.audioInput->tap == engine::Tap::PluginOutput) return false;
    if (track.frozen) return false;
    if (track.kind == "midi" || track.kind == "instrument") return track.monitorMode == 1;
    return (track.monitorMode == 1 || (track.monitorMode == 2 && armed)) && track.kind == "audio" &&
        (!track.inputRef || track.inputRef->starts_with("ext:"));
}

void appendAdmissionError(Result& result, const std::string& message) {
    if (!result.admissionError.empty()) result.admissionError.push_back('\n');
    result.admissionError += message;
}

// Each placeholder the source plays through, skipping one the playing engine holds, one switched off for
// good, and an effect after the tap.
template <class Visit>
void forEachUnavailable(const engine::Session& session, const Source& source,
                        const std::vector<std::int64_t>& playing, Visit&& visit) {
    if (!session.stats().placeholders) return;
    const auto& model = session.model();
    const auto tracks = offlineTracks(model, std::span(&source, 1),
                                      [&session](const rows::Track& track) { return session.buttonArmed(track); });
    for (std::size_t i = 0; i < session.entryCount(); ++i) {
        const auto& entry = session.entryAt(i);
        if (!entry.placeholder || entry.retired || entry.parked ||
            std::find(playing.begin(), playing.end(), entry.deviceId) != playing.end())
            continue;
        const auto track = tracks.find(entry.trackId);
        if (track == tracks.end()) continue;
        const auto device = std::find_if(model.devices.begin(), model.devices.end(),
                                         [&](const auto& row) { return row.id == entry.deviceId; });
        if (device != model.devices.end() && !device->enabled &&
            !automates(model, "device", entry.deviceId, kDeviceActivatorParamRef)) continue;
        if (!track->second && entry.resolvedPluginRef) {
            const auto ref = std::find_if(model.pluginRefs.begin(), model.pluginRefs.end(),
                [&](const auto& row) { return row.id == *entry.resolvedPluginRef; });
            if (ref != model.pluginRefs.end() && ref->subtype == "effect") continue;
        }
        visit(entry);
    }
}

void unavailableDevices(const engine::Session& session, const Job& job, const Control& control,
                        std::vector<std::string>& blocking, Result& result) {
    const bool allowBypass = control.offlineAdmission == OfflineAdmission::Foreground && control.onWarning;
    auto& messages = allowBypass ? result.warnings : blocking;
    forEachUnavailable(session, job.source, job.playingDevices, [&](const auto& entry) {
        auto message = entry.name + (allowBypass ? " was bypassed in the export because it is unavailable."
                                                 : " could not be loaded for the render.");
        if (!allowBypass) appendAdmissionError(result, message);
        if (!entry.error.empty()) message += " " + entry.error;
        messages.push_back(std::move(message));
    });
}

// A path's filename, folded as foldedFileName folds it.
std::string foldedFilename(const fs::path& path) {
    return foldedFileName(media::pathUtf8(path.filename()));
}
bool occupiedNative(const fs::path& path) {
    std::error_code error;const auto status=fs::symlink_status(path,error);
    if(error==std::errc::no_such_file_or_directory)return false;
    if(error)throw fs::filesystem_error("inspect export destination",path,error);
    return status.type()!=fs::file_type::not_found;
}
bool occupiedBeforePublication(const fs::path& path) {
    if(occupiedNative(path))return true;
    const auto key=foldedFilename(path);
    for(const auto& entry:fs::directory_iterator(path.parent_path()))
        if(foldedFilename(entry.path())==key)return true;
    return false;
}
std::vector<std::string> foldedOccupants(const fs::path& path) {
    const auto key=foldedFilename(path);
    std::vector<std::string> names;
    for(const auto& entry:fs::directory_iterator(path.parent_path()))
        if(foldedFilename(entry.path())==key)names.push_back(media::pathUtf8(entry.path().filename()));
    std::sort(names.begin(),names.end());
    return names;
}
media::FileIdentity ordinaryOutputIdentity(const fs::path& path) {
    std::error_code error;
    const auto status=fs::symlink_status(path,error);
    if(error || !fs::is_regular_file(status))
        throw std::runtime_error("Replace requires an existing ordinary file at the requested path");
    const auto identity=media::readFileIdentity(path,error);
    if(!identity)throw std::runtime_error("cannot identify replacement destination: "+error.message());
    return *identity;
}
void verifyReplacement(const Result& result) {
    const auto& binding=*result.replacement;
    if(result.output!=binding.target || foldedOccupants(result.output)!=binding.foldedNames)
        throw std::runtime_error("replacement path or folded collision set changed since preflight");
    if(!binding.existing) {
        if(occupiedNative(result.output))throw std::runtime_error("replacement destination arrived after absent preflight");
        return;
    }
    if(ordinaryOutputIdentity(result.output)!=*binding.existing)
        throw std::runtime_error("replacement destination identity changed since preflight");
    const auto digest=media::blake3File(result.output);
    if(!digest || digest.hex!=binding.blake3 || ordinaryOutputIdentity(result.output)!=*binding.existing)
        throw std::runtime_error("replacement destination contents or identity changed since preflight");
    if(foldedOccupants(result.output)!=binding.foldedNames)
        throw std::runtime_error("replacement collision set changed during validation");
}
std::string portableName(std::string name) {
    // The supplied text is a filename component and never becomes a path.
    for (char& c : name)
        if (static_cast<unsigned char>(c) < 32 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos) c = '_';
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
    if (name.empty() || name == "." || name == "..") throw std::invalid_argument("export name is empty");
    if (name.size() > 200) throw std::invalid_argument("export name exceeds 200 UTF-8 bytes");
    auto stem = name.substr(0, name.find('.'));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    for (char& c : stem) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    const bool numberedDevice = (stem.starts_with("COM") || stem.starts_with("LPT")) &&
        ((stem.size() == 4 && stem[3] >= '1' && stem[3] <= '9') ||
         stem.substr(3) == "\xC2\xB9" || stem.substr(3) == "\xC2\xB2" || stem.substr(3) == "\xC2\xB3");
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
        stem == "CONIN$" || stem == "CONOUT$" || numberedDevice) name = "_" + name;
    return name;
}

void validate(const Job& j) {
    if (j.project.empty() || j.directory.empty()) throw std::invalid_argument("project and output directory are required");
    if (j.collision != Collision::Fail && j.collision != Collision::Increment && j.collision != Collision::Replace)
        throw std::invalid_argument("unsupported export collision policy");
    if (!j.regionId && (j.beginSample < 0 || j.endSample <= j.beginSample)) throw std::invalid_argument("export range must be nonempty and nonnegative");
    if (!std::isfinite(j.session.sampleRate) || j.session.sampleRate < 44100 || j.session.sampleRate > 768000 ||
        std::floor(j.session.sampleRate) != j.session.sampleRate)
        throw std::invalid_argument("export sample rate must be an integer from 44100 through 768000");
    if (j.session.channels < 1 || j.session.channels > 64 || j.session.maxFrames < 1 || j.session.maxFrames > 4096)
        throw std::invalid_argument("export needs 1..64 channels and 1..4096 frames per block");
    if (j.session.precision != engine::Precision::Float32 && j.session.precision != engine::Precision::Float64)
        throw std::invalid_argument("unknown processing precision");
    if (j.regionId && *j.regionId <= 0) throw std::invalid_argument("region ID must be positive");
    if (j.source.trackId < 0 || (j.source.tap != engine::OfflineTap::PreFader && j.source.tap != engine::OfflineTap::PostFader))
        throw std::invalid_argument("invalid direct stem source or tap");
    if (j.encoding.format != audio::WavFormat::Float32 && j.encoding.format != audio::WavFormat::Pcm16 && j.encoding.format != audio::WavFormat::Pcm24)
        throw std::invalid_argument("unsupported export WAV encoding");
    if (j.encoding.dither != audio::WavDither::None && j.encoding.dither != audio::WavDither::Triangular && j.encoding.dither != audio::WavDither::Rectangular)
        throw std::invalid_argument("unsupported export dither");
    if (j.container == PcmContainer::Flac) {
        if (j.session.channels > 8 || j.encoding.format == audio::WavFormat::Float32 || j.session.sampleRate > 655350)
            throw std::invalid_argument("FLAC requires 16 or 24 bit audio, at most eight channels and at most 655350 Hz.");
        if (!flacExportAvailable()) throw std::runtime_error("FLAC export requires the pinned libFLAC build");
    }
    if (j.container == PcmContainer::Mp3) {
        const auto rate = j.session.sampleRate;
        if ((rate != 44100 && rate != 48000) || j.session.channels > 2 ||
            j.normalization.mode != NormalizeMode::Off)
            throw std::invalid_argument("MP3 needs one or two channels, 44.1/48 kHz and Normalize Off.");
        if (!mp3ExportAvailable()) throw std::runtime_error("MP3 export requires the pinned LAME build");
    }
    validateNiStems(j);
    validateNormalization(j.normalization,static_cast<std::uint32_t>(j.session.sampleRate),j.session.channels);
    const char* suffix = pcmSuffix(j.container);
    if (j.container != PcmContainer::Wav && j.niStems)
        throw std::invalid_argument("NI Stems require WAV capture.");
    if (j.exactPcmFilename) {
        if (j.exactWavFilename || j.niStems || j.collision == Collision::Increment)
            throw std::invalid_argument("A literal filename requires one PCM delivery.");
        const auto& literal = *j.exactPcmFilename;
        if (portableName(literal) != literal || !foldedFilename(media::pathFromUtf8(literal)).ends_with(suffix))
            throw std::invalid_argument("The selected filename does not match the export format.");
    }
    if (j.exactWavFilename) {
        if (j.container != PcmContainer::Wav || j.niStems || j.collision == Collision::Increment)
            throw std::invalid_argument("a literal WAV filename requires a single WAV with Fail or Replace");
        const auto& literal = *j.exactWavFilename;
        if (portableName(literal) != literal ||
            !foldedFilename(media::pathFromUtf8(literal)).ends_with(".wav"))
            throw std::invalid_argument("the selected WAV filename is not a portable literal .wav name");
    } else if (!j.exactPcmFilename) {
        (void)resolveName(j.nameTemplate, {"project","master","group","120",1,"region"});
    }
}
struct Stage {
    fs::path path;
    std::optional<StageCleanupFailure>& failure;
    Stage(const fs::path& parent, Result& result) : failure(result.stageCleanup) {
        static std::atomic<unsigned long long> serial{0};
        const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
        for (int attempt = 0; attempt < 128; ++attempt) {
            const auto next = parent / (".adi-render-" + std::to_string(tick) + "-" + std::to_string(serial.fetch_add(1)));
            std::error_code ec;
            if (fs::create_directory(next, ec)) { path = next; return; }
            if (ec && ec != std::errc::file_exists) throw fs::filesystem_error("create render stage", next, ec);
        }
        throw std::runtime_error("cannot reserve render stage");
    }
    ~Stage() { detail::discardStage(std::move(path), failure); }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;
};
std::int64_t addLatency(std::int64_t position, std::int64_t latency) {
    if (latency > 0 && position > std::numeric_limits<std::int64_t>::max() - latency)
        throw std::invalid_argument("export range plus latency overflows");
    return position + latency; // position >= 0; cached endpoint latency is the sum of two int32 values
}
std::int64_t positiveEnd(std::int64_t begin, std::int64_t length) {
    if (begin < 0 || length <= 0 || begin > std::numeric_limits<std::int64_t>::max()-length)
        throw std::invalid_argument("invalid export region bounds");
    return begin+length;
}
std::int64_t nsSample(std::int64_t ns, std::int64_t rate) {
    // Integer nearest-sample rounding, avoiding overflow even at INT64_MAX ns.
    constexpr std::int64_t billion=1000000000;
    return (ns/billion)*rate + ((ns%billion)*rate+billion/2)/billion;
}
std::int64_t tickSample(std::int64_t ticks, const engine::TempoMap& tempo, double rate) {
    const double sample=tempo.ticksToSeconds(ticks)*rate;
    if (!std::isfinite(sample) || sample < 0 || sample >= static_cast<double>(std::numeric_limits<std::int64_t>::max()))
        throw std::invalid_argument("export region exceeds the supported timeline");
    return static_cast<std::int64_t>(std::llround(sample));
}
void resolveRegion(Job& job, const rows::Model& model, const engine::TempoMap& tempo, NameContext& names) {
    const auto region=std::find_if(model.markers.begin(),model.markers.end(),
        [&](const auto& m) {return m.id==*job.regionId;});
    if (region==model.markers.end() || region->kind!="cycle")
        throw std::invalid_argument("export region must name a cycle marker");
    if (region->timeBase==0 && region->posTicks && region->lengthTicks) {
        const auto end=positiveEnd(*region->posTicks,*region->lengthTicks);
        job.beginSample=tickSample(*region->posTicks,tempo,job.session.sampleRate);
        job.endSample=tickSample(end,tempo,job.session.sampleRate);
    } else if (region->timeBase==1 && region->posNs && region->lengthNs) {
        const auto end=positiveEnd(*region->posNs,*region->lengthNs);
        const auto rate=static_cast<std::int64_t>(job.session.sampleRate);
        job.beginSample=nsSample(*region->posNs,rate);
        job.endSample=nsSample(end,rate);
    } else throw std::invalid_argument("export region has no length in its time base");
    if (job.endSample<=job.beginSample) throw std::invalid_argument("export region is shorter than one output sample");
    names.region=region->name;
}
using detail::Cancelled;
void cancellation(const Control& c) { if (c.stop.stop_requested()) throw Cancelled{}; }

template<typename Work>
void withMemberStop(Control& active, std::stop_token member, Work work) {
    if (!member.stop_possible())
        return work();
    const auto run = active.stop;
    if (!run.stop_possible()) {
        active.stop = member;
        return work();
    }
    std::stop_source either;
    active.stop = either.get_token();
    const auto stop = [&either] { (void)either.request_stop(); };
    std::stop_callback stopRun(run, stop);
    std::stop_callback stopMember(member, stop);
    work();
}
std::optional<std::string> comparableHash(std::string hash) {
    if(hash.size()!=64)return std::nullopt;
    for(auto& c:hash) {
        if(c>='A' && c<='F')c=static_cast<char>(c-'A'+'a');
        if(!((c>='0' && c<='9') || (c>='a' && c<='f')))return std::nullopt;
    }
    return hash;
}
std::string hashMedia(const fs::path& path,const Control& control) {
    cancellation(control);
    auto hash=media::blake3File(path,control.stop);
    if(hash.error==media::HashError::cancelled)throw Cancelled{};
    if(!hash)throw std::runtime_error("cannot hash export media: "+media::pathUtf8(path));
    cancellation(control);
    return std::move(hash.hex);
}
media::FileIdentity mediaIdentityAt(const fs::path& path) {
    std::error_code error;
    const auto identity=media::readFileIdentity(path,error);
    if(!identity)throw fs::filesystem_error("cannot identify export media",path,error);
    return *identity;
}
void captureMedia(const engine::ClipPlayback& playback,MediaVerification& report,const Control& control) {
    // Each distinct selected spelling incurs one native identity read. Keyed
    // lookup joins hard links, symlinks and native case aliases without pairwise
    // filesystem queries or a host-independent case-folding rule.
    std::map<fs::path,std::size_t> selectedPaths;
    std::map<media::FileIdentity,std::size_t> nativeFiles;
    for(const auto& source:playback.externalSources()) {
        cancellation(control);
        auto selected=selectedPaths.find(source.path);
        if(selected==selectedPaths.end()) {
            const auto native=mediaIdentityAt(source.path);
            const auto [found,inserted]=nativeFiles.try_emplace(native,report.identities.size());
            if(inserted) {
                MediaIdentity identity;
                identity.path=fs::canonical(source.path);
                identity.nativeIdentity=native;
                identity.blake3AtStart=hashMedia(identity.path,control);
                report.identities.push_back(std::move(identity));
            }
            selected=selectedPaths.emplace(source.path,found->second).first;
        }
        auto& identity=report.identities[selected->second];
        const auto expected=comparableHash(source.storedBlake3);
        identity.references.push_back({source.clipId,source.mediaId,source.path,source.storedBlake3,
            expected ? std::optional<bool>(*expected==identity.blake3AtStart) : std::nullopt});
        if(expected && *expected!=identity.blake3AtStart)
            throw std::runtime_error("export media differs from stored BLAKE3: "+media::pathUtf8(identity.path));
    }
    report.startComplete=true;
}
void verifyMedia(MediaVerification& report,const Control& control) {
    report.publicationVerified = false;
    std::map<fs::path,media::FileIdentity> selectedPaths;
    for(auto& identity:report.identities) {
        identity.blake3BeforePublication=hashMedia(identity.path,control);
        for(const auto& reference:identity.references) {
            cancellation(control);
            auto selected=selectedPaths.find(reference.selectedPath);
            if(selected==selectedPaths.end())
                selected=selectedPaths.emplace(reference.selectedPath,mediaIdentityAt(reference.selectedPath)).first;
            if(selected->second!=identity.nativeIdentity)
                throw std::runtime_error("export media path changed during render: "+media::pathUtf8(reference.selectedPath));
        }
        if(*identity.blake3BeforePublication!=identity.blake3AtStart)
            throw std::runtime_error("export media changed during render: "+media::pathUtf8(identity.path));
    }
    cancellation(control);
    report.publicationVerified=true;
}
} // namespace

void detail::checkBackgroundTimeline(std::int64_t endSample, double sampleRate) {
    // The engine renders from zero to preserve instruments, effects and automation, even for a late slice.
    constexpr std::int64_t hours = 2;
    if (endSample > hours * 3600 * static_cast<std::int64_t>(sampleRate))
        throw BackgroundDiskRefusal("The render exceeds the background render timeline limit of two hours.");
}

std::uint64_t detail::backgroundPcmBytes(std::uint64_t frames, std::int32_t channels, audio::WavFormat format) {
    // Ranges are bounded before multiplying. The fixed allowance covers PCM headers and filesystem rounding.
    const auto width = format == audio::WavFormat::Pcm16 ? 2u : format == audio::WavFormat::Pcm24 ? 3u : 4u;
    return frames * static_cast<std::uint64_t>(channels) * width + 64u * 1024u;
}

std::uint64_t detail::backgroundImageBytes(const Store& store) {
    SQLite::Statement count(store.db(), "PRAGMA main.page_count");
    SQLite::Statement size(store.db(), "PRAGMA main.page_size");
    if (!count.executeStep() || !size.executeStep())
        throw BackgroundDiskRefusal("The background render could not measure its project image.");
    const auto pages = count.getColumn(0).getInt64();
    const auto pageSize = size.getColumn(0).getInt64();
    // Allow for the private SQLite image and its rollback/WAL data while rebasing media hints.
    return 3u * static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(pageSize);
}

void detail::checkBackgroundDisk(const fs::path& directory, std::uint64_t peakBytes, std::uint64_t workBytes,
                                std::uint64_t alreadyStaged) {
    constexpr std::uint64_t gib = std::uint64_t{1} << 30;
    constexpr auto headroom = gib / 2;
    if (peakBytes > 4 * gib)
        throw BackgroundDiskRefusal("The render exceeds the background render staging limit of 4 GiB.");
    if (workBytes > 16 * gib)
        throw BackgroundDiskRefusal("The render exceeds the background render disk work limit of 16 GiB.");
    std::error_code error;
    const auto available = fs::space(directory, error).available;
    if (error || available == std::numeric_limits<std::uintmax_t>::max())
        throw BackgroundDiskRefusal("Free space could not be checked for the background render.");
    const auto remaining = peakBytes - (std::min)(peakBytes, alreadyStaged);
    if (available < headroom || remaining > available - headroom)
        throw BackgroundDiskRefusal("The background render cannot leave 512 MiB free on the destination disk.");
}

void detail::checkBackgroundOutput(const Job& job, const rows::Model* model, std::uint64_t privateBytes) {
    auto begin = job.beginSample;
    auto end = job.endSample;
    if (job.regionId) {
        if (!model) return; // The job runner checks again under its pinned SQLite read transaction.
        engine::TempoMap tempo;
        for (const auto& event : model->tempo)
            tempo.events.push_back({event.posTicks, event.bpm, static_cast<int>(event.curve)});
        if (tempo.events.empty() || tempo.events.front().posTicks != 0)
            tempo.events.insert(tempo.events.begin(), {0, 120.0, 0});
        Job resolved = job;
        NameContext names;
        resolveRegion(resolved, *model, tempo, names);
        begin = resolved.beginSample;
        end = resolved.endSample;
    }
    checkBackgroundTimeline(end, job.session.sampleRate);
    const auto frames = static_cast<std::uint64_t>(end - begin);
    if (job.niStems) {
        // Keep five stereo WAVs, the five AAC intermediates, and the final mux at once.
        // Budget a full ADTS-size AAC packet plus index bytes per LC block, including encoder padding.
        const auto pcm = 5u * backgroundPcmBytes(frames, 2, audio::WavFormat::Float32);
        const auto packets = (frames + 1023u) / 1024u + 8u;
        const auto aac = 10u * packets * (8192u + 16u) + (std::uint64_t{1} << 20);
        checkBackgroundDisk(job.directory, privateBytes + pcm + aac, privateBytes + 2u * pcm + aac);
        return;
    }
    const auto wav = backgroundPcmBytes(frames, job.session.channels, job.encoding.format);
    const auto converted = job.container == PcmContainer::Aiff ? wav :
                           job.container == PcmContainer::Flac ? wav + wav/8 + 65536 : 0;
    const auto spool = job.normalization.mode == NormalizeMode::Off ? 0 :
        frames * static_cast<std::uint64_t>(job.session.channels) * sizeof(double);
    const auto passes = job.normalization.mode == NormalizeMode::Loudness ? maxLoudnessEncodingPasses : 1u;
    // Every normalization pass rereads the spool, encodes the same WAV, then measures it.
    const auto work = spool ? spool + passes * (spool + 2u * wav) : wav;
    checkBackgroundDisk(job.directory, privateBytes + spool + wav + converted,
                        privateBytes + work + (converted ? wav + converted : 0));
}

std::string offlineAdmissionError(const rows::Model& model, std::span<const Source> sources, OfflineAdmission,
                                  const ShownArm& armed, const ShownNames& shown) {
    const auto named = [&shown](const rows::Track& track) {
        if (const auto found = shown.find(track.id); found != shown.end()) return found->second;
        return track.name.empty() ? "Track #" + std::to_string(track.id) : track.name;
    };
    const auto monitors = [&](const rows::Track& track) {
        return inputMonitor(track, armed ? armed(track) : track.recordArmed);
    };
    struct HardwareOutput { bool midi = false, audio = false; };
    std::map<std::int64_t, HardwareOutput> hardwareOutputs;
    for (const auto& route : model.routing) {
        if (!route.enabled || route.srcKind != "track" || route.dstKind != "hw_out" || route.kind == "vca") continue;
        auto& output = hardwareOutputs[route.srcId];
        if (route.midiOutput) output.midi = true;
        else output.audio = true;
    }
    if (model.staleFrozenTracks.empty() && hardwareOutputs.empty() &&
        std::none_of(model.tracks.begin(), model.tracks.end(), monitors))
        return {};
    const auto tracks = offlineTracks(model, sources, armed);
    bool includeExternalMidi = false;
    std::map<std::int64_t, const rows::Track*> byId;
    if (std::any_of(hardwareOutputs.begin(), hardwareOutputs.end(), [](const auto& output) {
            return output.second.midi;
        })) {
        std::optional<std::int64_t> mainId;
        for (const auto& track : model.tracks)
            if (track.kind == "master" && (!mainId || track.id < *mainId)) mainId = track.id;
        const bool includesMain = mainId && std::any_of(sources.begin(), sources.end(), [&](const auto& source) {
            return source.trackId == 0 || source.trackId == *mainId;
        });
        const bool includesLiveAudio = std::any_of(model.tracks.begin(), model.tracks.end(), [&](const auto& track) {
            return track.kind == "audio" && tracks.contains(track.id) && monitors(track);
        });
        // Hardware MIDI can send even when its local PCM path never reaches the mix.
        // A live hardware return may also depend on outboard MIDI. The project
        // stores the two endpoints independently, with no record of the physical patch.
        includeExternalMidi = includesMain || includesLiveAudio;
        if (includeExternalMidi)
            for (const auto& track : model.tracks) byId.emplace(track.id, &track);
    }
    const auto inFrozenGroup = [&](const rows::Track& track) {
        auto parent = track.parentId;
        for (std::size_t depth = 0; parent && depth < byId.size(); ++depth) {
            const auto found = byId.find(*parent);
            if (found == byId.end()) break;
            const auto& ancestor = *found->second;
            if (ancestor.kind == "group" && ancestor.frozen) return true;
            parent = ancestor.parentId;
        }
        return false;
    };
    std::string error;
    for (const auto& track : model.tracks) {
        const bool inAudioPath = tracks.contains(track.id);
        const bool midi = track.kind == "midi" || track.kind == "instrument";
        const auto output = hardwareOutputs.find(track.id);
        const bool activeOutput = output != hardwareOutputs.end() && canUnmute(model, track);
        const bool hardwareMidi = activeOutput && midi && output->second.midi;
        if (!inAudioPath && !(includeExternalMidi && hardwareMidi && !track.frozen && !inFrozenGroup(track))) continue;
        if (std::binary_search(model.staleFrozenTracks.begin(), model.staleFrozenTracks.end(), track.id)) {
            if (!error.empty()) error.push_back('\n');
            error += named(track);
            error += " has a stale freeze after a change to clip volume or Auto Fades."
                     " Unfreeze and freeze it again before rendering.";
            continue;
        }
        if (track.frozen) continue;
        const bool hardwareAudio = inAudioPath && activeOutput && track.kind != "vca" && output->second.audio;
        const bool hardware = hardwareMidi || hardwareAudio;
        const bool monitoring = inAudioPath && monitors(track);
        if (!hardware && !monitoring) continue;
        if (!error.empty()) error.push_back('\n');
        error += named(track);
        if (hardware) {
            error += " sends ";
            error += hardwareMidi && hardwareAudio ? "audio and MIDI" : hardwareMidi ? "MIDI" : "audio";
            error += " to hardware and needs real-time rendering.";
        }
        if (monitoring) {
            if (hardware) error += " It also";
            error += midi ? " monitors live MIDI input." : " monitors live audio input.";
        }
    }
    return error;
}

std::string offlineAdmissionError(const engine::Session& session, std::span<const Source> sources,
                                  OfflineAdmission admission, const ShownNames& shown) {
    return offlineAdmissionError(session.model(), sources, admission,
                                 [&session](const rows::Track& track) { return session.buttonArmed(track); }, shown);
}

std::vector<std::string> unavailableForExport(const engine::Session& session, std::span<const Source> sources) {
    std::vector<std::string> names;
    for (const auto& source : sources)
        forEachUnavailable(session, source, {}, [&](const auto& entry) {
            if (std::find(names.begin(), names.end(), entry.name) == names.end()) names.push_back(entry.name);
        });
    return names;
}

namespace {
// Playback skips a row with no valid owner and an unsupported rack with all inside it (ADR-0253). Only
// the first stops an export; the second is left out, as playback leaves it out (SC-689).
bool skipsOwnerlessRow(const engine::Session& session) {
    if (!session.stats().skipped) return false;
    const engine::DeviceLayout layout(session.model());
    return std::ranges::any_of(session.model().devices, [&](const rows::Device& row) { return !layout.trackOf(row.id); });
}
} // namespace

std::vector<std::string> unplayableForExport(const engine::Session& session, std::span<const Source> sources) {
    std::vector<std::string> names;
    if (!session.stats().skipped) return names;
    const auto& model = session.model();
    const engine::DeviceLayout layout(model);
    const auto tracks = offlineTracks(model, sources,
                                      [&session](const rows::Track& track) { return session.buttonArmed(track); });
    for (const auto& row : model.devices) {
        if (!row.isRack || layout.unsupportedRack(row.id) != &row) continue;
        const auto track = layout.trackOf(row.id);
        if (track && tracks.contains(*track) && std::find(names.begin(), names.end(), row.name) == names.end())
            names.push_back(row.name);
    }
    return names;
}

const char* pcmSuffix(PcmContainer container) {
    switch (container) {
    case PcmContainer::Wav: return ".wav";
    case PcmContainer::Aiff: return ".aiff";
    case PcmContainer::Flac: return ".flac";
    case PcmContainer::Mp3: return ".mp3";
    }
    throw std::invalid_argument("Unsupported PCM export format.");
}

std::string resolveName(const std::string& pattern, const NameContext& context) {
    std::string name;
    for (std::size_t at = 0; at < pattern.size();) {
        const char c = pattern[at++];
        if ((c == '{' || c == '}') && at < pattern.size() && pattern[at] == c) {
            name += c; ++at; continue;
        }
        if (c == '}') throw std::invalid_argument("unmatched closing brace in export name");
        if (c != '{') { name += c; continue; }
        const auto end = pattern.find('}', at);
        if (end == std::string::npos) throw std::invalid_argument("unclosed brace in export name");
        const auto token = pattern.substr(at, end - at);
        if (token == "project") name += context.project;
        else if (token == "track") name += context.track;
        else if (token == "group") name += context.group;
        else if (token == "bpm") name += context.bpm;
        else if (token == "region") name += context.region;
        else if (token == "counter") name += std::to_string(context.counter);
        else throw std::invalid_argument("unknown export name token: " + token);
        at = end + 1;
    }
    return portableName(std::move(name));
}

void validateOutputName(const fs::path& output) {
    if (media::pathUtf8(output.filename()).size() > 200)
        throw std::invalid_argument("final export name exceeds 200 UTF-8 bytes");
}

struct detail::DeferredDelivery {
    using Reservations = std::map<fs::path, std::set<std::string>>;
    Reservations* reservations{};
    fs::path source, directory;
    std::stop_token memberStop;
    const char* collisionMessage{};
    bool wav = false;

    ~DeferredDelivery() {
        std::optional<StageCleanupFailure> ignored;
        discardStage(std::move(directory), ignored);
    }

    // Writers are closed once the renderer returns. Leave any residual
    // working files for the ordinary final cleanup to retry and report.
    void discardIntermediates() const noexcept {
        try {
            if (source.parent_path() != directory)
                return;
            std::vector<fs::path> intermediates;
            for (const auto& entry : fs::directory_iterator(directory))
                if (entry.path() != source)
                    intermediates.push_back(entry.path());
            for (const auto& path : intermediates) {
                std::error_code ignored;
                fs::remove_all(path, ignored);
            }
        } catch (...) {}
    }
};

void detail::prepareOutput(Result& result,Collision collision,const char* suffix,const char* collisionMessage,
                           const DeferredDelivery* deferred) {
    result.replacement.reset();
    if(collision!=Collision::Fail && collision!=Collision::Increment && collision!=Collision::Replace)
        throw std::invalid_argument("unsupported export collision policy");
    validateOutputName(result.output);
    const auto directory=result.output.parent_path();
    if(!fs::is_directory(directory))throw std::runtime_error("export directory does not exist");
    const std::set<std::string>* reserved = nullptr;
    if (deferred) {
        const auto& reservations = *deferred->reservations;
        if (const auto it = reservations.find(fs::canonical(directory)); it != reservations.end())
            reserved = &it->second;
    }
    if(collision==Collision::Replace) {
        if (reserved && reserved->contains(foldedFilename(result.output)))
            throw std::runtime_error(collisionMessage);
        // Freeze the resolved parent so a later working-directory or parent
        // symlink change cannot silently redirect the selected delivery.
        result.output=fs::canonical(directory)/result.output.filename();
        ReplacementBinding binding;binding.target=result.output;
        binding.foldedNames=foldedOccupants(result.output);
        if(!occupiedNative(result.output)) {
            if(!binding.foldedNames.empty())
                throw std::runtime_error("Replace refuses a fold-only collision at another spelling");
        } else {
            binding.existing=ordinaryOutputIdentity(result.output);
            if(binding.foldedNames.size()>1)
                throw std::runtime_error("Replace refuses an ambiguous folded collision set");
            if(!binding.foldedNames.empty() &&
                ordinaryOutputIdentity(result.output.parent_path()/media::pathFromUtf8(binding.foldedNames.front()))!=*binding.existing)
                throw std::runtime_error("Replace refuses a folded collision with another file");
            const auto digest=media::blake3File(result.output);
            if(!digest)throw std::runtime_error("cannot hash replacement destination");
            binding.blake3=digest.hex;
        }
        result.replacement=std::move(binding);
        verifyReplacement(result);
        return;
    }
    std::set<std::string> names;
    if (reserved)
        names = *reserved;
    std::uint64_t entries = names.size();
    for(const auto& entry:fs::directory_iterator(directory)) {
        if(entries==std::numeric_limits<std::uint64_t>::max()-2)
            throw std::runtime_error("export directory has too many entries");
        ++entries;names.insert(foldedFilename(entry.path()));
    }
    // One directory inventory for all candidates. Native lookup additionally
    // catches aliases (including Windows short names) absent from that inventory.
    const auto occupied=[&](const fs::path& path) {
        return names.contains(foldedFilename(path)) || occupiedNative(path);
    };
    if(!occupied(result.output))return;
    if(collision==Collision::Fail)throw std::runtime_error(collisionMessage);
    const auto filename=media::pathUtf8(result.output.filename());
    const std::string_view extension(suffix);
    if(extension.empty() || !filename.ends_with(extension))throw std::invalid_argument("invalid export suffix");
    const auto stem=filename.substr(0,filename.size()-extension.size());
    // N entries bound N+1 numbered candidates, in addition to the original
    // (which might be a native short-name alias of a numbered long name).
    for(std::uint64_t offset=0;offset<=entries;++offset) {
        const auto ordinal=offset+2;
        result.output=directory/media::pathFromUtf8(stem+" ("+std::to_string(ordinal)+")"+std::string(extension));
        validateOutputName(result.output); // includes both increment and entire suffix
        if(!occupied(result.output))return;
    }
    throw std::runtime_error("export collision set changed during preflight; retry");
}

void detail::discardStage(fs::path&& directory, std::optional<StageCleanupFailure>& failure) noexcept {
    if (directory.empty())
        return;
    std::error_code error;
    try {
        fs::remove_all(directory, error);
    } catch (const std::bad_alloc&) {
        error = std::make_error_code(std::errc::not_enough_memory);
    } catch (...) {
        error = std::make_error_code(std::errc::io_error);
    }
    if (error) failure.emplace(StageCleanupFailure{std::move(directory), error});
}

void detail::retainIntermediateMedia(Result& delivery, Result& intermediate) {
    if (!intermediate.mediaVerification || !intermediate.mediaVerification->startComplete ||
        !intermediate.mediaVerification->publicationVerified)
        throw std::runtime_error("NI intermediate render has no complete media verification");
    for (auto& warning : intermediate.warnings)
        if (std::find(delivery.warnings.begin(), delivery.warnings.end(), warning) == delivery.warnings.end())
            delivery.warnings.push_back(std::move(warning));
    auto& observed = *intermediate.mediaVerification;
    if (!delivery.mediaVerification) {
        auto& baseline = delivery.mediaVerification.emplace(std::move(observed));
        // An intermediate WAV's check is not evidence that the final container
        // is ready to publish. Keep only the start evidence at this point.
        baseline.publicationVerified = false;
        for (auto& identity : baseline.identities) identity.blake3BeforePublication.reset();
        return;
    }
    const auto& baseline = delivery.mediaVerification->identities;
    const auto sameInput = [](const MediaIdentity& original, const MediaIdentity& current) {
        return original.path == current.path && original.nativeIdentity == current.nativeIdentity &&
            original.blake3AtStart == current.blake3AtStart && original.references == current.references;
    };
    if (!std::equal(baseline.begin(), baseline.end(), observed.identities.begin(), observed.identities.end(), sameInput))
        throw std::runtime_error("NI Stems input media changed between renders");
}

void detail::publishVerifiedOutput(const fs::path& stage, Result& result, const Control& control,
                                   const char* collisionMessage, JobId id) {
    cancellation(control);
    if (!result.mediaVerification || !result.mediaVerification->startComplete)
        throw std::runtime_error("export has no complete input media capture");
    verifyMedia(*result.mediaVerification, control);
    std::function<void()> checkRevision;
    if (control.revisionCurrent)
        checkRevision = [&] {
            const bool current = result.snapshot && control.revisionCurrent(id, *result.snapshot);
            cancellation(control);
            if (!current) {
                result.projectStale = true;
                throw std::runtime_error("the project changed during the render");
            }
        };
    auto hooks = control.publicationHooks;
    hooks.stop = control.stop;
    detail::publishOutput(stage, result, std::move(hooks), collisionMessage, checkRevision);
}

namespace {
void reportPublishedWav(const Control& control, JobId id) noexcept {
    if (control.wavProgress) {
        // A display update cannot change the state of the published file.
        try { control.wavProgress(id, 1.0); } catch (...) {}
    }
}
} // namespace

void detail::deliverStagedOutput(const fs::path& source, fs::path& stage, Result& result, const Control& control,
                                 const char* collisionMessage, JobId id, bool wav) {
    if (auto* deferred = control.deferredDelivery) {
        cancellation(control);
        deferred->source = source;
        (*deferred->reservations)[fs::canonical(result.output.parent_path())].insert(foldedFilename(result.output));
        deferred->collisionMessage = collisionMessage;
        deferred->wav = wav;
        deferred->directory = std::exchange(stage, {});
        return;
    }
    publishVerifiedOutput(source, result, control, collisionMessage, id);
    if (wav)
        reportPublishedWav(control, id);
}

namespace {
bool checkPublicationTarget(const Result& result, const char* collisionMessage) {
    // The chosen spelling is frozen. This is a fresh folded check, not an
    // atomic cross-process folded reservation; native no-clobber still follows.
    const bool replacing=result.replacement && result.replacement->existing.has_value();
    if(result.replacement) {
        if(!replacing)verifyReplacement(result);
        else if(result.output!=result.replacement->target)
            throw std::runtime_error("replacement path changed since preflight");
    } else if(occupiedBeforePublication(result.output))throw std::runtime_error(collisionMessage);
    return replacing;
}
}

void detail::publishOutput(const fs::path& stage, Result& result, media::PublishHooks hooks,
                          const char* collisionMessage, const std::function<void()>& beforePublish) {
    const bool replacing = checkPublicationTarget(result, collisionMessage);
    std::exception_ptr validationFailure;
    std::function<std::error_code()> validate;
    if (beforePublish) {
        validate = [&] {
            try {
                beforePublish();
            } catch (const Cancelled&) {
                return std::make_error_code(std::errc::operation_canceled);
            } catch (...) {
                // Keep the renderer's exact diagnostic across the native
                // publisher's non-throwing rename boundary.
                validationFailure = std::current_exception();
                return std::make_error_code(std::errc::operation_not_permitted);
            }
            return std::error_code{};
        };
    }
    media::ReplaceHooks replaceHooks;
    if(replacing) {
        replaceHooks.rename=hooks.rename;replaceHooks.syncDirectory=hooks.syncDirectory;
        replaceHooks.syncFile=hooks.syncFile;replaceHooks.retryWait=hooks.retryWait;replaceHooks.stop=hooks.stop;
        replaceHooks.expectedTarget=result.replacement->existing;
        replaceHooks.validateTarget=[&](const fs::path&) {
            verifyReplacement(result);
            return validate ? validate() : std::error_code{};
        };
    }
    // Reserve the fallback message before the irreversible commit point.
    result.publication.emplace(PublicationReport{false, false,
        "file published; durability could not be confirmed"});
    auto published = [&] {
        try {
            return replacing ? media::replaceFile(stage, result.output, std::move(replaceHooks)) :
                media::detail::publishCheckedFile(stage, result.output, std::move(hooks), validate);
        } catch (...) {
            result.publication.reset();
            throw;
        }
    }();
    if (published.status != media::PublishStatus::published) {
        result.publication.reset();
        if (validationFailure)
            std::rethrow_exception(validationFailure);
        if (published.status == media::PublishStatus::cancelled)
            throw Cancelled{};
        throw std::runtime_error(published.status == media::PublishStatus::exists
                                     ? collisionMessage : published.error);
    }
    result.state = JobState::Completed;
    auto& report = *result.publication;
    report.durabilityConfirmed = published.durabilityConfirmed;
    report.usedFallback = published.usedFallback;
    if (!published.warning.empty()) report.warning = std::move(published.warning);
    else if (report.durabilityConfirmed) report.warning.clear();
}

void detail::publishOutput(const fs::path& stage, Result& result, media::PublicationReceipt& receipt,
                          media::PublicationReceiptHooks hooks, const char* collisionMessage) {
    if (checkPublicationTarget(result, collisionMessage))
        throw std::logic_error("replacement is incompatible with provisional export delivery");
    result.publication.emplace(PublicationReport{false, false,
        "file published; durability could not be confirmed"});
    const auto delivered = receipt.publish(stage, result.output, hooks);
    if (delivered.error) {
        result.publication.reset();
        if (delivered.error == std::errc::file_exists)
            throw std::runtime_error(collisionMessage);
        throw std::runtime_error("atomic publication: " + delivered.error.message());
    }
    result.state = JobState::Completed;
    result.publication->durabilityConfirmed = !delivered.directoryError;
    if (!delivered.directoryError)
        result.publication->warning.clear();
}

void detail::admitHeavyRender(Control& control, const char* label) {
    if (control.heavyJob) {
        if (control.heavyJob != currentHeavyJobLease().lock())
            throw std::runtime_error("The render's job admission has ended.");
    } else {
        const auto playback = control.offlineAdmission == OfflineAdmission::Background
            ? HeavyJobPlayback::stoppedOnly : HeavyJobPlayback::unrestricted;
        control.heavyJob = tryStartHeavyJob(label, playback);
        if (!control.heavyJob) {
            if (const auto running = currentHeavyJob())
                throw std::runtime_error("Wait for " + running->label + " before starting another render.");
            throw std::runtime_error("Stop playback and recording before rendering.");
        }
    }
    if (!control.heavyJob->readyForRender())
        throw std::runtime_error("Wait for playback to stop before rendering.");
    if (!control.stop.stop_possible()) control.stop = control.heavyJob->stopToken();
}

void detail::destroyOfflineSession(engine::Session* session, const Control& control) {
    if (!control.onHost) {
        delete session;
        return;
    }
    device::DeviceHost::OfflineTeardown teardown;
    control.onHost([session, &teardown] {
        session->devices().deferOfflineTeardownTo(teardown);
        delete session;
    });
    while (!teardown.empty()) control.onHost([&] { teardown.destroyLast(); });
}

void detail::loadOfflineSession(engine::Session& session, const Store& store, engine::DeviceLoader loader,
                                engine::SessionSpec spec, const Control& control,
                                const std::function<void(const engine::Session&)>& afterModel) {
    const auto hostStep = [&](auto&& step) {
        cancellation(control);
        const auto run = [&] {
            cancellation(control);
            if (!step()) throw std::runtime_error(session.error());
        };
        if (control.onHost) control.onHost(run);
        else run();
        cancellation(control);
    };
    if (control.heavyJob) control.heavyJob->setStage(HeavyJobPhase::preparing);
    engine::Session::LoadProgress progress;
    hostStep([&] {
        if (!session.beginLoadFromSnapshot(store, std::move(loader), spec)) return false;
        progress = session.loadProgress();
        return true;
    });
    if (afterModel) afterModel(session);
    while (progress.completedDevices < progress.totalDevices) {
        if (control.heavyJob)
            control.heavyJob->setStage(HeavyJobPhase::loadingDevices, progress.completedDevices,
                                       progress.totalDevices, progress.nextDevice);
        hostStep([&] {
            if (!session.loadNextDevice(store)) return false;
            progress = session.loadProgress();
            return true;
        });
    }
    if (control.heavyJob)
        control.heavyJob->setStage(HeavyJobPhase::buildingGraph, progress.completedDevices, progress.totalDevices);
    hostStep([&] { return session.finishLoad(store); });
    if (control.heavyJob) control.heavyJob->setStage(HeavyJobPhase::rendering);
}

Result renderWav(Job job, engine::DeviceLoader loader, Control control,
                       JobId id, std::uint64_t counter) {
    return detail::renderWavPrepared(std::move(job),std::move(loader),std::move(control),id,counter,{});
}
Result detail::renderWavPrepared(Job job, engine::DeviceLoader loader, Control control,
                       JobId id, std::uint64_t counter,const std::function<void(const Result&)>& prepared) {
    Result result;
    try {
        const RenderAdmission admission(control, "Audio render");
        cancellation(control);
        validate(job);
        if (job.niStems) throw std::invalid_argument("renderWav requires a WAV job; use renderNiStems for NI Stems");
        const bool background = control.offlineAdmission == OfflineAdmission::Background;
        if (background) detail::checkBackgroundOutput(job);
        StoreError error = StoreError::Ok;
        const auto& sourceProject = control.pinnedProject ? control.pinnedProject->path() : job.project;
        auto store = Store::open(sourceProject, error, true);
        if (!store || error != StoreError::Ok) throw std::runtime_error(std::string("open export project: ") + toString(error));
        const auto onHost = [&](std::function<void()> action) {
            if (control.onHost) control.onHost(std::move(action));
            else action();
        };
        const auto destroy = [&](engine::Session* value) { detail::destroyOfflineSession(value, control); };
        std::unique_ptr<engine::Session, decltype(destroy)> owned(nullptr, destroy);
        onHost([&] {
            owned.reset(new engine::Session);
            owned->graph().setFadeFrames(0);
        });
        auto& session = *owned;
        NameContext names;
        names.counter = counter;
        {
            // Metadata, device states and playback rows describe one database
            // revision, sampled when this job starts, never when it is queued.
            SQLite::Transaction snapshot(store->db());
            // Pin the read revision before loading devices (which may service
            // external writers). Do not use headSeq(): it also returns null on
            // read errors, indistinguishable there from the legitimate base.
            std::int64_t journalHead = 0;
            {
                SQLite::Statement head(store->db(), "SELECT head_seq FROM op_branches WHERE is_current=1");
                if (!head.executeStep()) throw std::runtime_error("export project has no current journal branch");
                if (!head.getColumn(0).isNull()) journalHead = head.getColumn(0).getInt64();
            }
            auto renderSpec=job.session;
            renderSpec.performanceState=false;
            renderSpec.exporting=true;
            renderSpec.synchronousClipReads=true;
            detail::loadOfflineSession(session, *store, std::move(loader), renderSpec, control,
                [&](const engine::Session& candidate) {
                    if (background && job.regionId) detail::checkBackgroundOutput(job, &candidate.model());
                    result.admissionError = offlineAdmissionError(candidate, std::span(&job.source, 1),
                                                                  control.offlineAdmission, control.shownNames);
                    if (!result.admissionError.empty()) throw std::runtime_error(result.admissionError);
                });
            auto blockingProblems = session.exportBlockingProblems();
            // SC-479: what plays must be in the file. A plug-in the playing
            // engine holds that refused a second instance (one instance per
            // computer, no memory left) is named, never silently left out.
            for (const auto device : job.playingDevices) {
                const auto* entry = session.entryFor(device);
                if (entry && entry->placeholder && !entry->retired) {
                    const auto message = entry->name +
                        " plays in the song but could not be loaded a second time for the export";
                    appendAdmissionError(result, message + ".");
                    blockingProblems.push_back(message + (entry->error.empty() ? std::string() : ": " + entry->error));
                }
            }
            unavailableDevices(session, job, control, blockingProblems, result);
            if (skipsOwnerlessRow(session) || !blockingProblems.empty()) {
                std::string why = "Some parts of this song cannot be exported";
                for (const auto& problem : blockingProblems) why += "\n" + problem;
                throw std::runtime_error(why);
            }
            names.project = store->db().execAndGet("SELECT name FROM project WHERE id=1").getString();
            const auto& tracks = session.model().tracks;
            auto selected = tracks.end();
            for (auto it = tracks.begin(); it != tracks.end(); ++it)
                if (job.source.trackId ? it->id == job.source.trackId : it->kind == "master") { selected=it; break; }
            if (selected == tracks.end()) {
                result.admissionError = job.source.trackId ? "The selected export track is missing."
                                                          : "The project has no Main track to export.";
                throw std::runtime_error("export source track is missing");
            }
            job.source.trackId = selected->id;
            names.track = selected->name;
            auto parent = selected;
            for (std::size_t depth = 0; parent != tracks.end() && depth < tracks.size(); ++depth) {
                if (parent->kind == "group") { names.group=parent->name; break; }
                if (!parent->parentId) break;
                const auto idOfParent = *parent->parentId;
                parent = std::find_if(tracks.begin(), tracks.end(), [idOfParent](const auto& t) {return t.id==idOfParent;});
            }
            const auto snap = engine::SnapshotBuilder::fromStore(*store);
            if (job.regionId) resolveRegion(job, session.model(), *snap->tempo, names);
            names.bpm = textproj::renderF64(snap->tempo->bpmAt(snap->tempo->secondsToTicks(
                static_cast<double>(job.beginSample) / job.session.sampleRate)));
            result.snapshot = RenderSnapshot{journalHead, job.source, job.beginSample, job.endSample,
                job.session.sampleRate, job.regionId, names};
            snapshot.commit();
        }
        if (control.onWarning)
            for (const auto& warning : result.warnings) {
                cancellation(control);
                control.onWarning(warning);
            }
        const auto* suffix = pcmSuffix(job.container);
        if (job.container == PcmContainer::Aiff)
            audio::validateAiffSize(static_cast<std::uint64_t>(job.endSample - job.beginSample),
                                    static_cast<std::uint16_t>(job.session.channels), job.encoding.format);
        const auto& exactFilename = job.exactPcmFilename ? job.exactPcmFilename : job.exactWavFilename;
        const auto filename = exactFilename ? *exactFilename : resolveName(job.nameTemplate, names) + suffix;
        result.output = job.directory / media::pathFromUtf8(filename);
        detail::prepareOutput(result,job.collision,suffix,"export destination already exists",control.deferredDelivery);
        if(prepared)prepared(result);
        const auto* graph = session.graph().currentGraph();
        if (!graph) throw std::runtime_error("export has no master graph");
        const auto endpoint = session.offlineOutput(job.source.trackId, job.source.tap);
        if (!endpoint) {
            const auto sourceName = names.track.empty() ? "Track #" + std::to_string(job.source.trackId) : names.track;
            result.admissionError = sourceName + " has no audio output at the selected tap.";
            throw std::runtime_error("export source has no audio output at the selected tap");
        }
        result.mediaVerification.emplace();
        captureMedia(*session.clips(),*result.mediaVerification,control);
        const auto latency = endpoint->latency;
        const auto nodeLatency = graph->outputLatencyOf(endpoint->node);
        auto& coalescer = session.devices().coalescer();
        coalescer.setQuietPeriodMs(0); // offline jobs must not outrun the live debounce
        const auto reports = coalescer.stats().reports;
        const auto rawBegin = addLatency(job.beginSample, latency);
        const auto rawEnd = addLatency(job.endSample, latency);
        const auto total = static_cast<std::uint64_t>(job.endSample - job.beginSample);
        const auto leadingSilence = rawBegin < 0 ? (std::min)(total, static_cast<std::uint64_t>(-rawBegin)) : 0;
        const auto channels = static_cast<std::size_t>(job.session.channels);
        const auto block = static_cast<std::size_t>(job.session.maxFrames);
        std::vector<float> narrow(channels * block);
        std::vector<double> interleaved(channels * block);
        std::vector<double> wide(job.session.precision == engine::Precision::Float64 ? channels * block : 0);
        std::vector<float*> fp(channels);
        std::vector<double*> dp(wide.empty() ? 0 : channels);
        for (std::size_t c = 0; c < channels; ++c) {
            fp[c] = narrow.data() + c * block;
            if (!wide.empty()) dp[c] = wide.data() + c * block;
        }
        Stage stage(job.directory, result);
        const bool mp3 = job.container == PcmContainer::Mp3;
        const bool flac = job.container == PcmContainer::Flac;
        const bool aiff = job.container == PcmContainer::Aiff;
        const auto staged = stage.path / (mp3 ? "render.mp3" : "render.wav");
        std::unique_ptr<Mp3Writer> mp3Writer;
        std::unique_ptr<audio::WavWriter> writer;
        std::unique_ptr<NormalizationCapture> normalized;
        if (mp3)
            mp3Writer = std::make_unique<Mp3Writer>(staged, static_cast<unsigned>(job.session.sampleRate),
                                                    static_cast<unsigned>(channels), total);
        else if(job.normalization.mode==NormalizeMode::Off)
            writer=std::make_unique<audio::WavWriter>(staged,static_cast<std::uint32_t>(job.session.sampleRate),
                static_cast<std::uint16_t>(channels),job.encoding.format,nullptr,std::uint64_t{1}<<32,
                job.encoding.dither,job.encoding.ditherSeed^counter);
        else normalized=std::make_unique<NormalizationCapture>(stage.path/"capture.f64",static_cast<std::uint32_t>(job.session.sampleRate),job.session.channels,job.normalization);
        auto write=[&](std::uint32_t frames) {
            const std::span<const double> samples(interleaved.data(),static_cast<std::size_t>(frames)*channels);
            if (mp3Writer) mp3Writer->write(samples,frames);
            else if (normalized) normalized->append(samples,frames);
            else writer->write(interleaved.data(),frames);
            result.framesWritten+=frames;
        };
        const auto passes = job.normalization.mode == NormalizeMode::Loudness ? maxLoudnessEncodingPasses :
                            (normalized ? 1u : 0u);
        const double totalWork = static_cast<double>(leadingSilence) +
                                 static_cast<double>((std::max)(std::int64_t{0}, rawEnd)) +
                                 static_cast<double>(total) * (2.0 * passes + (mp3 || flac || aiff ? 1.0 : 0.0)); // encode and measure each pass
        BackgroundBudget budget;
        double workDone = 0;
        auto advanceWork = [&](std::uint32_t frames) {
            if (background) budget.yieldIfNeeded();
            if (!control.wavProgress && !control.heavyJob) return;
            workDone += frames;
            // Keep the last percentage for verification and publication.
            const auto fraction = (std::min)(workDone / totalWork, 0.99);
            if (control.heavyJob) control.heavyJob->setProgress(fraction);
            if (control.wavProgress) control.wavProgress(id, fraction);
            cancellation(control);
        };
        auto progress = [&](std::uint32_t frames) {
            if (control.progress) control.progress(id, result.framesWritten, total);
            cancellation(control);
            advanceWork(frames);
        };
        const auto clipFailure = [&](std::string reason) {
            for (const auto& problem : session.clips()->decodeProblems()) reason += ". " + problem;
            return std::runtime_error(reason);
        };
        progress(0);
        if (!session.clips()->waitForWarp(control.stop)) {
            cancellation(control);
            throw clipFailure("export Warp preparation failed");
        }
        // Signed output latency may map a requested position before transport
        // zero: that is silence, not a negative locate (which clamps).
        for (auto silence = leadingSilence; silence > 0;) {
            const auto frames = static_cast<std::uint32_t>((std::min)(silence, static_cast<std::uint64_t>(block)));
            write(frames);
            silence -= frames;
            progress(frames);
        }
        session.transport().loop(0, 0, false);
        session.transport().locate(0);
        session.transport().play();
        const auto started = std::chrono::steady_clock::now();
        auto service = [&] {
            cancellation(control);
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
            onHost([&] {
                if (control.serviceHost) control.serviceHost();
                cancellation(control);
                session.tick(elapsed);
            });
            // A shorter branch can change compensation without changing the
            // master's total latency. Any latency/shape report invalidates the run.
            if (coalescer.stats().reports != reports || session.graph().currentGraph() != graph ||
                graph->outputLatencyOf(endpoint->node) != nodeLatency ||
                graph->offlineOutputLatencyOf(endpoint->node) != latency)
                throw std::runtime_error("device latency or topology changed during export; retry after it settles");
        };
        // Preroll from zero preserves instruments, effects and automation.
        for (std::int64_t at = 0; at < rawEnd;) {
            service();
            if (!session.clips()->prime(std::chrono::seconds(10), control.stop)) {
                cancellation(control);
                throw clipFailure("export clip read failed or timed out");
            }
            const auto frames = static_cast<std::int32_t>((std::min)(static_cast<std::int64_t>(block), rawEnd - at));
            engine::AudioIo io;
            io.out = dp.empty() ? fp.data() : nullptr;
            io.out64 = dp.empty() ? nullptr : dp.data();
            io.numOut = job.session.channels; io.frames = frames;
            engine::AudioIo processIo;
            processIo.frames = frames;
            // The whole graph, including unexported sidechains and returns.
            if (auto blockError = session.renderOfflineBlock(processIo); !blockError.empty())
                throw std::runtime_error(blockError);
            if (!graph->copyNodeOutput(endpoint->node, io)) throw std::runtime_error("export source has no complete rendered block");
            if (session.clips()->readErrors() || session.clips()->underrunSamples())
                throw clipFailure("export clip read failed or underrun");
            const auto first = (std::max)(at, rawBegin);
            const auto last = at + frames;
            // Validate preroll too: a nonfinite value may poison later state.
            for (std::int32_t f = 0; f < frames; ++f) for (std::size_t c = 0; c < channels; ++c) {
                const auto i = static_cast<std::size_t>(f);
                const double value = dp.empty() ? static_cast<double>(fp[c][i]) : dp[c][i];
                if (!std::isfinite(value) || (!normalized && job.encoding.format == audio::WavFormat::Float32 &&
                    std::abs(value) > static_cast<double>(std::numeric_limits<float>::max())))
                    throw std::runtime_error("nonfinite or out-of-range audio during export");
                if (at + f >= first)
                    interleaved[static_cast<std::size_t>(at + f - first) * channels + c] = value;
            }
            if (first < last) {
                const auto count = static_cast<std::uint32_t>(last - first);
                write(count);
            }
            at = last;
            progress(static_cast<std::uint32_t>(frames));
        }
        if (result.framesWritten != total) throw std::runtime_error("export produced an incomplete range");
        service(); // include reports raised by the final process call
        const auto serviceEncoding = [&] {
            cancellation(control);
            if (control.serviceHost) onHost(control.serviceHost);
            cancellation(control);
        };
        if (mp3Writer) mp3Writer->finish(serviceEncoding,advanceWork);
        else if (normalized)
            result.normalization = normalized->finish(staged,job.encoding.format,job.encoding.dither,
                                                       job.encoding.ditherSeed^counter,serviceEncoding,advanceWork);
        else writer->close();
        cancellation(control);
        if (control.heavyJob) control.heavyJob->setStage(HeavyJobPhase::finalizing);
        auto delivery = staged;
        if (flac) {
            delivery = stage.path / "render.flac";
            encodeStagedFlac(staged,delivery,serviceEncoding,advanceWork);
            cancellation(control);
        } else if (aiff) {
            delivery = stage.path / "render.aiff";
            audio::writeAiffFromWav(staged, delivery, [&] {
                serviceEncoding();
                if (background) budget.yieldIfNeeded();
            }, advanceWork);
            cancellation(control);
        }
        detail::deliverStagedOutput(delivery, stage.path, result, control, "export destination already exists", id, true);
    } catch (const Cancelled&) {
        result.state = JobState::Cancelled;
    } catch (const detail::BackgroundDiskRefusal& e) {
        result.state = JobState::Failed;
        result.error = result.admissionError = e.what();
    } catch (const std::exception& e) {
        result.state = JobState::Failed; result.error = e.what();
    } catch (...) {
        result.state = JobState::Failed; result.error = "unknown exception during export";
    }
    return result;
}

namespace {
constexpr std::string_view pinnedPrefix = ".adi-export-";
void removePinnedFiles(const fs::path& path) noexcept {
    for (const char* suffix : {"", "-journal", "-wal", "-shm"}) {
        auto file = path;
        file += suffix;
        std::error_code ignored;
        fs::remove(file, ignored);
    }
}
// A copy no export holds: its export ended without removing it. Each one is
// removed under an exclusive lease, which no live export's copy grants.
void sweepPinnedCopies(const fs::path& folder) noexcept {
    std::vector<fs::path> found;
    try {
        std::error_code error;
        for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
            const auto name = media::pathUtf8(it->path().filename());
            if (name.size() > pinnedPrefix.size() + 4 && name.starts_with(pinnedPrefix) && name.ends_with(".adi"))
                found.push_back(it->path());
        }
    } catch (...) {
        return; // a name that is not text is not one of ours
    }
    for (const auto& path : found) {
        std::error_code error;
        if (const auto held = media::ProjectFileLease::openExclusive(path, error))
            removePinnedFiles(path);
    }
}
} // namespace

std::shared_ptr<const PinnedProject> PinnedProject::capture(Store& live) {
    if (live.projectFileMoved()) throw std::runtime_error(kProjectMoved);
    const auto folder = media::projectFolder(live);
    sweepPinnedCopies(folder);
    static std::atomic<std::uint64_t> sequence{0};
    // Owned from the moment the file exists, so a failed copy leaves nothing
    // behind; held under its lease, so another export's sweep keeps it.
    std::shared_ptr<PinnedProject> pinned;
    for (unsigned attempt = 0; attempt < 128 && !pinned; ++attempt) {
        auto candidate = folder / (std::string(pinnedPrefix) +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
            std::to_string(sequence.fetch_add(1)) + ".adi");
        if (occupiedNative(candidate)) continue;
        std::error_code error;
        auto lease = media::ProjectFileLease::createShared(candidate, error);
        if (!lease) continue;
        pinned.reset(new PinnedProject(std::move(candidate)));
        pinned->lease_ = std::move(lease);
    }
    if (!pinned) throw std::runtime_error("the song could not be copied for the export");
    const auto& path = pinned->path();
    {
        SQLite::Database copy(media::pathUtf8(path), SQLite::OPEN_READWRITE);
        {
            SQLite::Backup backup(copy, live.db());
            if (backup.executeStep() != SQLITE_DONE)
                throw std::runtime_error("the song could not be copied for the export");
        }
        // Use a rollback journal so the detached render leaves no WAL beside it.
        (void)copy.execAndGet("PRAGMA journal_mode=DELETE");
        SQLite::Transaction transaction(copy);
        plugin_editor_save::materialize(copy);
        transaction.commit();
    }
    return pinned;
}
PinnedProject::~PinnedProject() {
    lease_.reset(); // a held lease keeps the file open where it cannot be removed
    removePinnedFiles(path_);
}

Result renderMasterWav(Job job, engine::DeviceLoader loader, Control control,
                       JobId id, std::uint64_t counter) {
    if (job.source.trackId != 0 || job.source.tap != engine::OfflineTap::PostFader) {
        Result result;
        result.state = JobState::Failed;
        result.error = "renderMasterWav requires the default master source; use renderWav for stems";
        return result;
    }
    return renderWav(std::move(job), std::move(loader), std::move(control), id, counter);
}

JobId Queue::add(Job job) {
    validate(job);
    if (next_ == std::numeric_limits<JobId>::max()) throw std::overflow_error("export job IDs exhausted");
    const auto id = next_++;
    jobs_.push_back({id, std::move(job), {}});
    return id;
}
bool Queue::update(JobId id, Job job) {
    const auto it = std::find_if(jobs_.begin(), jobs_.end(), [id](const Entry& e) {return e.id==id;});
    if (it == jobs_.end() || it->result.state != JobState::Pending) return false;
    validate(job); it->job = std::move(job); return true;
}
bool Queue::remove(JobId id) {
    const auto it = std::find_if(jobs_.begin(), jobs_.end(), [id](const Entry& e) {return e.id==id;});
    if (it == jobs_.end() || it->result.state == JobState::Running) return false;
    jobs_.erase(it); return true;
}
bool Queue::retry(JobId id) {
    for (auto& e : jobs_) if (e.id==id && (e.result.state==JobState::Failed || e.result.state==JobState::Cancelled)) {
        e.result = {}; return true;
    }
    return false;
}

std::string serializeRunManifest(const RunReport& run) {
    using Json = nlohmann::json;
    const auto identityScheme = [](media::FileIdentityScheme scheme) {
        switch(scheme){
        case media::FileIdentityScheme::Posix:return "posix";
        case media::FileIdentityScheme::Windows128:return "windows_file_id_128";
        case media::FileIdentityScheme::WindowsLegacy64:return "windows_legacy_64";
        }
        return "unknown";
    };
    const auto stateName = [](JobState state) {
        switch (state) {
        case JobState::Pending: return "pending";
        case JobState::Running: return "running";
        case JobState::Completed: return "completed";
        case JobState::Failed: return "failed";
        case JobState::Cancelled: return "cancelled";
        }
        return "unknown";
    };
    const auto optionalNumber = [](const std::optional<double>& value) -> Json {
        return value ? Json(*value) : Json(nullptr);
    };
    const auto identityValue = [&](const media::FileIdentity& identity) -> Json {
        return {{"volume",identity.volume},{"file",identity.file},
                {"file_high",identity.fileHigh},{"scheme",identityScheme(identity.scheme)}};
    };
    const auto sourceValue = [](const Source& source) -> Json {
        return {{"track_id", source.trackId},
                {"tap", source.tap == engine::OfflineTap::PreFader ? "pre_fader" : "post_fader"}};
    };
    const auto snapshotValue = [&](const RenderSnapshot& snapshot) -> Json {
        return {{"journal_head", snapshot.journalHead}, {"source", sourceValue(snapshot.source)},
            {"begin_sample", snapshot.beginSample}, {"end_sample", snapshot.endSample},
            {"sample_rate", snapshot.sampleRate},
            {"region_id", snapshot.regionId ? Json(*snapshot.regionId) : Json(nullptr)},
            {"names", {{"project", snapshot.names.project}, {"track", snapshot.names.track},
                {"group", snapshot.names.group}, {"bpm", snapshot.names.bpm},
                {"counter", snapshot.names.counter}, {"region", snapshot.names.region}}}};
    };
    Json manifest{{"version", 1}, {"planned_count", run.plannedCount},
                  {"capture_complete", run.captureComplete}, {"members", Json::array()}};
    for (const auto& member : run.members) {
        Json item{{"id", member.id}, {"state", member.started ? stateName(member.state) : "unstarted"},
                  {"removed_before_start", member.removedBeforeStart},
                  {"job_capture", member.job ? (member.jobCapturedAtStart ? "job_start" : "run_entry") : "unavailable"},
                  {"job", nullptr}, {"result", nullptr},
                  {"journal_head", nullptr}, {"media_identities", nullptr}};
        if (member.job) {
            const auto& job = *member.job;
            Json profile{{"sample_rate", job.session.sampleRate}, {"channels", job.session.channels},
                {"max_frames", job.session.maxFrames},
                {"processing_precision", job.session.precision == engine::Precision::Float64 ? "float64" : "float32"},
                {"delay_compensation", job.session.delayCompensation},
                {"external_tempo_bpm", optionalNumber(job.session.externalTempoBpm)},
                {"container", job.niStems ? "ni_stems_mp4" : job.container == PcmContainer::Mp3 ? "mp3" :
                              job.container == PcmContainer::Flac ? "flac" :
                              job.container == PcmContainer::Aiff ? "aiff" : "wav"},
                {"wav_encoding", job.encoding.format == audio::WavFormat::Float32 ? "float32" :
                    (job.encoding.format == audio::WavFormat::Pcm16 ? "pcm16" : "pcm24")},
                {"dither", job.encoding.dither == audio::WavDither::None ? "none" :
                    (job.encoding.dither == audio::WavDither::Triangular ? "triangular" : "rectangular")},
                {"dither_seed", job.encoding.ditherSeed},
                {"normalization", {{"mode", job.normalization.mode == NormalizeMode::Off ? "off" :
                    (job.normalization.mode == NormalizeMode::Peak ? "peak" : "loudness")},
                    {"target_lufs", job.normalization.targetLufs},
                    {"true_peak_ceiling_db", job.normalization.truePeakCeilingDb},
                    {"channel_weights", job.normalization.channelWeights}}}};
            if (job.container == PcmContainer::Mp3) {
                profile["wav_encoding"] = nullptr;
                profile["dither"] = "none";
                profile["mp3_bit_rate_kbps"] = 320;
            }
            if (job.niStems) {
                profile["ni_stems"] = {{"bit_rate_per_stream", job.niStems->bitRate}, {"stems", Json::array()}};
                for (const auto& stem : job.niStems->stems)
                    profile["ni_stems"]["stems"].push_back({{"source", sourceValue(stem.source)},
                        {"name", stem.name}, {"color", stem.color}});
            }
            item["job"] = {{"project", media::pathUtf8(job.project)}, {"directory", media::pathUtf8(job.directory)},
                {"name_template", job.nameTemplate}, {"source", sourceValue(job.source)},
                {"collision",job.collision==Collision::Fail ? "fail" : job.collision==Collision::Increment ? "increment" : "replace"},
                {"requested_range", {{"begin_sample", job.beginSample}, {"end_sample", job.endSample},
                    {"region_id", job.regionId ? Json(*job.regionId) : Json(nullptr)}}},
                {"requested_profile", std::move(profile)}};
            if (job.exactWavFilename) item["job"]["exact_wav_filename"] = *job.exactWavFilename;
            if (job.container != PcmContainer::Wav) item["job"]["delivery_suffix"] = pcmSuffix(job.container);
            if (job.exactPcmFilename) item["job"]["exact_pcm_filename"] = *job.exactPcmFilename;
        }
        if (member.result) {
            const auto& result = *member.result;
            Json value{{"output", media::pathUtf8(result.output)}, {"frames_written", result.framesWritten},
                {"error", result.error}, {"publication", nullptr}, {"stage_cleanup", nullptr},
                {"normalization", nullptr},
                {"resolved_snapshot", nullptr}, {"ni_stem_snapshots", Json::array()}, {"media_verification", nullptr}};
            if (result.projectStale) value["project_stale"] = true;
            if(result.replacement) {
                const auto& binding=*result.replacement;
                value["replacement_preflight"]={{"target",media::pathUtf8(binding.target)},
                    {"existing_identity",binding.existing ? identityValue(*binding.existing) : Json(nullptr)},
                    {"blake3",binding.blake3},{"folded_names",binding.foldedNames}};
            }
            if(result.mediaVerification) {
                const auto& verification=*result.mediaVerification;
                value["media_verification"]={{"scope","external_audio_clips"},
                    {"start_complete",verification.startComplete},{"publication_verified",verification.publicationVerified}};
                item["media_identities"]=Json::array();
                for(const auto& identity:verification.identities) {
                    Json mediaValue{{"path",media::pathUtf8(identity.path)}, {"blake3_at_start",identity.blake3AtStart},
                        {"native_identity",identityValue(identity.nativeIdentity)},
                        {"blake3_before_publication",identity.blake3BeforePublication ? Json(*identity.blake3BeforePublication) : Json(nullptr)},
                        {"references",Json::array()}};
                    for(const auto& reference:identity.references)
                        mediaValue["references"].push_back({{"clip_id",reference.clipId},{"media_id",reference.mediaId},
                            {"selected_path",media::pathUtf8(reference.selectedPath)},
                            {"stored_blake3",reference.storedBlake3},
                            {"matches_stored",reference.matchesStored ? Json(*reference.matchesStored) : Json(nullptr)}});
                    item["media_identities"].push_back(std::move(mediaValue));
                }
            }
            if (result.snapshot) {
                item["journal_head"] = result.snapshot->journalHead;
                value["resolved_snapshot"] = snapshotValue(*result.snapshot);
            }
            for (const auto& stem : result.stemSnapshots)
                value["ni_stem_snapshots"].push_back(snapshotValue(stem));
            if (result.publication) value["publication"] = {
                {"durability_confirmed", result.publication->durabilityConfirmed},
                {"used_fallback", result.publication->usedFallback}, {"warning", result.publication->warning}};
            if (result.stageCleanup) value["stage_cleanup"] = {
                {"directory", media::pathUtf8(result.stageCleanup->directory)},
                {"error_code", result.stageCleanup->error.value()},
                {"error_category", result.stageCleanup->error.category().name()},
                {"error", result.stageCleanup->error.message()}};
            if (result.normalization) {
                const auto& report = *result.normalization;
                value["normalization"] = {{"source_lufs", optionalNumber(report.sourceLufs)},
                    {"source_sample_peak_db", optionalNumber(report.sourceSamplePeakDb)},
                    {"source_true_peak_db", optionalNumber(report.sourceTruePeakDb)},
                    {"output_lufs", optionalNumber(report.outputLufs)},
                    {"output_true_peak_db", optionalNumber(report.outputTruePeakDb)},
                    {"applied_gain_db", report.appliedGainDb}, {"ceiling_limited", report.ceilingLimited},
                    {"encoding_passes", report.encodingPasses}};
            }
            item["result"] = std::move(value);
        }
        manifest["members"].push_back(std::move(item));
    }
    return manifest.dump(2);
}

namespace {
struct BackgroundProjectCapture {
    std::shared_ptr<const PinnedProject> snapshot;
    std::exception_ptr failure;
};

std::map<fs::path, BackgroundProjectCapture> captureBackgroundProjects(
    std::span<const Entry> entries, std::stop_token stop) {
    std::map<fs::path, BackgroundProjectCapture> captures;
    // The same database reached through aliases may have different relative media roots.
    std::map<std::pair<media::FileIdentity, fs::path>, std::shared_ptr<const PinnedProject>> shared;
    for (const auto& entry : entries) {
        if (stop.stop_requested()) break;
        if (entry.result.state != JobState::Pending) continue;
        const auto& path = entry.job.project;
        auto [at, inserted] = captures.try_emplace(path);
        if (!inserted) continue;
        auto& capture = at->second;
        try {
            std::error_code identityError;
            const auto identity = media::readFileIdentity(path, identityError);
            if (!identity) throw std::runtime_error("cannot identify the background render project");
            StoreError error{};
            auto source = Store::open(path, error, true);
            if (!source || error != StoreError::Ok)
                throw std::runtime_error(std::string("open background render project: ") + toString(error));
            const auto key = std::pair(*identity, media::projectFolder(*source));
            const auto existing = shared.find(key);
            auto snapshot = existing == shared.end() ? PinnedProject::capture(*source) : existing->second;
            if (media::readFileIdentity(path, identityError) != identity)
                throw std::runtime_error("the background render project was replaced during capture");
            if (existing == shared.end()) shared.emplace(key, snapshot);
            capture.snapshot = std::move(snapshot);
        } catch (...) {
            capture.failure = std::current_exception();
        }
    }
    return captures;
}
} // namespace

void Queue::run(engine::DeviceLoader loader, Control control, const QueueObserver& observer) {
    if (running_) throw std::logic_error("export queue is already running");
    const detail::RenderAdmission admission(control, "Export queue", true);
    running_ = true;
    struct Reset { bool& value; ~Reset() {value=false;} } reset{running_};
    // Freeze the run's membership/order. Reentrant callbacks may add jobs for
    // the next run, or edit/remove a not-yet-started job without invalidating us.
    std::vector<JobId> pending;
    for (const auto& e : jobs_) if (e.result.state==JobState::Pending) pending.push_back(e.id);
    lastRun_ = {};
    lastRun_.plannedCount = pending.size();
    try {
        lastRun_.members.reserve(pending.size());
        for (const auto& entry : jobs_) {
            if (entry.result.state != JobState::Pending) continue;
            RunMember member;
            member.id = entry.id;
            try { member.job = entry.job; }
            catch (...) { lastRun_.captureComplete = false; }
            lastRun_.members.push_back(std::move(member));
        }
    } catch (...) {
        lastRun_.members.clear();
        lastRun_.captureComplete = false;
    }
    // A direct background run pins its projects before any member can render
    // or invoke a callback. Foreground callers may choose their own snapshot.
    const bool pinBackground = control.offlineAdmission == OfflineAdmission::Background &&
                               !control.pinnedProject && !observer.pinnedProject;
    const auto captures = pinBackground ? captureBackgroundProjects(jobs_, control.stop)
                                        : std::map<fs::path, BackgroundProjectCapture>{};
    // Every run has a run-wide stop: the admission above makes it the heavy
    // job's, which the registry's Cancel fires even when the caller supplied
    // no token. So a batch always stages its members, and that stop cancels
    // every staged member until the first native delivery succeeds. A single
    // member settles as it finishes.
    const bool defer = pending.size() > 1;
    detail::DeferredDelivery::Reservations reservations;
    std::vector<detail::DeferredDelivery> deferred(defer ? pending.size() : 0);
    const auto settle = [&](Entry& entry, std::size_t index) {
        if (!lastRun_.members.empty()) {
            auto& member = lastRun_.members[index];
            member.state = entry.result.state;
            try { member.result = entry.result; }
            catch (...) { member.result.reset(); lastRun_.captureComplete = false; }
        }
        if (observer.finished)
            observer.finished(entry.id, entry.result);
    };
    for (std::size_t index = 0; index < pending.size(); ++index) {
        const auto id = pending[index];
        if (control.stop.stop_requested()) break;
        auto* member = lastRun_.members.empty() ? nullptr : &lastRun_.members[index];
        const auto it = std::find_if(jobs_.begin(), jobs_.end(), [id](const Entry& e) {return e.id==id;});
        if (it==jobs_.end() || it->result.state!=JobState::Pending) {
            if (member) member->removedBeforeStart = it==jobs_.end();
            continue;
        }
        const Job job = it->job;
        const auto requested = observer.start ? observer.start(id) : std::optional{std::stop_token{}};
        if (!requested) {
            jobs_.erase(it);
            if (member) member->removedBeforeStart = true;
            continue;
        }
        it->result.state = JobState::Running;
        if (member) {
            member->started = true;
            member->state = JobState::Running;
            try { member->job = job; member->jobCapturedAtStart = true; }
            catch (...) { member->job.reset(); lastRun_.captureComplete = false; }
        }
        Result result;
        try {
            Control active = control;
            if (observer.pinnedProject || pinBackground) {
                try {
                    if (observer.pinnedProject) {
                        active.pinnedProject = observer.pinnedProject(id);
                    } else {
                        const auto at = captures.find(job.project);
                        if (at == captures.end())
                            throw std::runtime_error("the background render project changed after the batch started");
                        if (at->second.failure) std::rethrow_exception(at->second.failure);
                        active.pinnedProject = at->second.snapshot;
                    }
                    if (control.offlineAdmission == OfflineAdmission::Background && !active.pinnedProject)
                        throw std::runtime_error("the background render project has no captured snapshot");
                } catch (...) {
                    result.admissionError = "The project could not be captured for the render.";
                    throw;
                }
            }
            if (defer) {
                auto& delivery = deferred[index];
                delivery.reservations = &reservations;
                delivery.memberStop = *requested;
                active.deferredDelivery = &delivery;
            }
            withMemberStop(active, *requested, [&] {
                // The enqueue ordinal is stable across removal/retry. Reusing a
                // vector index would reuse names of completed files after removal.
                result = job.niStems ? renderNiStems(job, loader, std::move(active), id, id)
                                     : renderWav(job, loader, std::move(active), id, id);
            });
        } catch (const std::exception& e) {
            result.state = JobState::Failed; result.error = e.what();
        } catch (...) {
            result.state = JobState::Failed; result.error = "cannot initialize export job";
        }
        for (auto& e : jobs_) if (e.id==id) {
            e.result=std::move(result);
            if (defer && !deferred[index].directory.empty()) {
                deferred[index].discardIntermediates();
                e.result.state = JobState::Running;
            } else {
                settle(e, index);
            }
            break;
        }
    }
    bool committing = false;
    for (std::size_t index = 0; index < deferred.size(); ++index) {
        auto& delivery = deferred[index];
        if (delivery.directory.empty())
            continue;
        const auto id = pending[index];
        const auto findEntry = [&] {
            return std::find_if(jobs_.begin(), jobs_.end(), [id](const Entry& e) {return e.id == id;});
        };
        const auto staged = findEntry();
        if (staged == jobs_.end())
            continue;
        // A host callback can add another job and reallocate jobs_. The
        // running entry is still immutable, but its address need not survive.
        Result result = std::move(staged->result);
        try {
            Control active = control;
            if (committing)
                active.stop = {};
            withMemberStop(active, delivery.memberStop, [&] {
                detail::publishVerifiedOutput(delivery.source, result, active, delivery.collisionMessage, id);
            });
            // A late run stop cannot turn an irreversible delivery into a
            // cancelled batch. Member-specific tokens remain effective.
            committing = true;
        } catch (const Cancelled&) {
            result.state = JobState::Cancelled;
        } catch (const std::exception& e) {
            result.state = JobState::Failed;
            result.error = e.what();
        } catch (...) {
            result.state = JobState::Failed;
            result.error = "cannot publish export job";
        }
        detail::discardStage(std::exchange(delivery.directory, {}), result.stageCleanup);
        const bool publishedWav = result.state == JobState::Completed && delivery.wav;
        if (const auto entry = findEntry(); entry != jobs_.end()) {
            entry->result = std::move(result);
            settle(*entry, index);
        }
        if (publishedWav)
            reportPublishedWav(control, id);
    }
    for (auto& member : lastRun_.members) if (!member.started)
        member.removedBeforeStart = std::none_of(jobs_.begin(), jobs_.end(),
            [&](const Entry& entry) { return entry.id==member.id; });
}
} // namespace adi::render
