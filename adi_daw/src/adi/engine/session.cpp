// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/device_param_ref.hpp"
#include "adi/engine/midi_hardware.hpp"
#include "adi/freeze_groups.hpp"
#include "adi/freeze_state.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/row_capture.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
//
// The session. See session.hpp for the three decisions; this file is their
// mechanics. ADR-0122.

#include "adi/engine/session.hpp"
#include "adi/engine/rack_gate.hpp"
#include "adi/engine/midi_expression_clock.hpp"
#include "adi/engine/project_view.hpp"

#include "adi/applied_batches_detail.hpp"
#include "adi/blob.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/audio/io_audit.hpp"
#include "juce/clap_host.hpp"
#include "adi/engine/audio_recording.hpp"
#include "adi/engine/launch_audio_runtime.hpp"
#include "adi/engine/launch_capture.hpp"
#include "adi/engine/launch_follow_playback.hpp"
#include "adi/engine/scene_follow_clock.hpp"
#include "adi/engine/launch_ops.hpp"
#include "adi/engine/launch_paged_audio.hpp"
#include "adi/engine/midi_input_capture.hpp"
#include "adi/gesture_capture_detail.hpp"
#include "adi/render/heavy_job.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <map>
#include <numbers>
#include <limits>
#include <cmath>
#include <cstddef>
#include <condition_variable>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <functional>
#include <mutex>
#include <thread>

namespace adi::engine {
namespace {

constexpr std::size_t kMaximumStoredLaunchTracks = 1024;
constexpr double kMetronomeNominalAmplitude = 0.8;
constexpr double kMetronomeCeilingKnee = 0.95;
constexpr double kMetronomeDecayBoostStartDb = 2.0;
constexpr double kMetronomeLongestDecay = 2.0; // multiplier at the top of the level range
std::atomic<std::uint64_t> nextLaunchIncarnation{1};

double clickDecay(const MetronomeOptions& click, double rate) noexcept {
    const double seconds = click.sound == MetronomeSound::Wood ? 0.002 : click.sound == MetronomeSound::Click ? 0.0015 : 0.004;
    const double boost = std::max(0., click.levelDb - kMetronomeDecayBoostStartDb) /
                         (kMetronomeMaxLevelDb - kMetronomeDecayBoostStartDb);
    const double duration = seconds * (1. + boost * (kMetronomeLongestDecay - 1.));
    return std::exp(-1. / (duration * rate));
}

double softCeilingClick(double sample) noexcept {
    const auto magnitude = std::abs(sample);
    if (magnitude <= kMetronomeCeilingKnee)
        return sample;
    // A slope of one at the knee, then a smooth approach to full scale.
    constexpr double headroom = 1. - kMetronomeCeilingKnee;
    const auto excess = magnitude - kMetronomeCeilingKnee;
    return std::copysign(kMetronomeCeilingKnee + headroom * excess / (headroom + excess), sample);
}

bool pinnedLegatoTarget(const LaunchSlot& slot, std::int64_t scene) noexcept {
    return slot.scene == scene && slot.legato && slot.physicalFrames > 0;
}

bool pinnedLegatoLoop(const LaunchSlot& slot) noexcept {
    return slot.legato && slot.physicalFrames > 0 && slot.physicalLoopEndFrame > 0;
}

bool retainedPinnedLegatoLoop(const LaunchSlot& slot, std::span<const LaunchSlot> slots,
                             std::int64_t scene) noexcept {
    if (!pinnedLegatoLoop(slot)) return false;
    const auto cell = std::ranges::lower_bound(slots,std::pair{slot.track,scene},{},[](const LaunchSlot& candidate) {
        return std::pair{candidate.track,candidate.scene};
    });
    return cell != slots.end() && cell->track == slot.track && cell->scene == scene && !cell->clip && !cell->hasStop;
}

bool hasReadyPhysicalSource(const LaunchAudioClip* clip, const LaunchSlot& slot) noexcept {
    return clip && slot.physicalStartFrame >= 0 && slot.physicalFrames > 0 &&
        !clip->followsTempo() && clip->latencySamples() == 0 &&
        static_cast<std::uint64_t>(slot.physicalStartFrame) + static_cast<std::uint64_t>(slot.physicalFrames) <= clip->frames();
}

bool hasCompletePhysicalWindow(const LaunchAudioProject& bank, const LaunchSlot& slot) noexcept {
    const auto* clip = bank.clip(slot.clip);
    return hasReadyPhysicalSource(clip,slot) &&
        (!clip->pageReader() || clip->pageReader()->allPhysicalPhasesPrimed(slot.clip));
}

bool samePhysicalWindow(const LaunchSlot& before, const LaunchSlot& after) noexcept {
    return before.track == after.track && before.physicalStartFrame == after.physicalStartFrame &&
        before.physicalFrames == after.physicalFrames && before.physicalLoopBeginFrame == after.physicalLoopBeginFrame &&
        before.physicalLoopEndFrame == after.physicalLoopEndFrame;
}

bool sameLogicalWarpWindow(const LaunchSlot& before, const LaunchSlot& after) noexcept {
    return before.track == after.track && before.startTick == after.startTick && before.endTick == after.endTick &&
        before.loopStartTick == after.loopStartTick && before.loopEndTick == after.loopEndTick;
}

bool sameNativeWarpWindow(const LaunchAudioClip* beforeAudio, const LaunchSlot& before,
                          const LaunchAudioClip* afterAudio, const LaunchSlot& after) noexcept {
    const auto nativeWarp = [](const LaunchAudioClip* clip) {
        return clip && clip->followsTempo() && clip->latencySamples() == 0;
    };
    return nativeWarp(beforeAudio) && nativeWarp(afterAudio) && beforeAudio->usesPages() == afterAudio->usesPages() &&
        sameLogicalWarpWindow(before,after);
}

bool samePreparedWarpWindow(const LaunchAudioClip* beforeAudio, const LaunchSlot& before,
                            const LaunchAudioClip* afterAudio, const LaunchSlot& after) noexcept {
    return beforeAudio && afterAudio && beforeAudio->latencySamples() > 0 &&
        beforeAudio->latencySamples() == afterAudio->latencySamples() && sameLogicalWarpWindow(before,after);
}

const LaunchSlot* sceneCell(const LaunchView& view, std::int64_t track, std::int64_t scene) noexcept {
    const auto key = std::pair{track,scene};
    const auto address = [](const LaunchSlot& slot) { return std::pair{slot.track,slot.scene}; };
    const auto it = std::ranges::lower_bound(view.slots,key,{},address);
    return it != view.slots.end() && address(*it) == key ? &*it : nullptr;
}

bool retainsTrack(const LaunchView& view, std::int64_t track, std::int64_t scene) noexcept {
    const auto* cell = sceneCell(view,track,scene);
    return cell && !cell->clip && !cell->hasStop;
}

bool unpinnedNativeOneShot(const LaunchAudioProject& media, const LaunchSlot& slot) noexcept {
    if (!slot.nativePcmClock || slot.physicalFrames > 0 || slot.legato || slot.loopEndTick > slot.loopStartTick)
        return false;
    const auto* pcm = media.clip(slot.clip);
    return pcm && pcm->hasDirectPcm();
}

bool sameNativeOneShotWindow(const LaunchAudioProject& before, const LaunchSlot& oldSlot,
                             const LaunchAudioProject& after, const LaunchSlot* newSlot) noexcept {
    if (!newSlot || newSlot->clip != oldSlot.clip || !unpinnedNativeOneShot(before,oldSlot) ||
        !unpinnedNativeOneShot(after,*newSlot)) return false;
    const auto* oldPcm = before.clip(oldSlot.clip);
    const auto* newPcm = after.clip(newSlot->clip);
    return oldPcm->sameResidentSourceShape(*newPcm) &&
        oldPcm->frameForTick(oldSlot.startTick,before.bpm()) == newPcm->frameForTick(newSlot->startTick,after.bpm()) &&
        oldPcm->frameForTick(oldSlot.endTick,before.bpm()) == newPcm->frameForTick(newSlot->endTick,after.bpm());
}

std::string deviceRef(const rows::Device& row) {
    std::string s = "devices#" + std::to_string(row.id);
    if (!row.name.empty()) s += " (" + row.name + ")";
    return s;
}

std::vector<std::uint8_t> toU8(const std::vector<std::byte>& in) {
    std::vector<std::uint8_t> out(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) out[i] = static_cast<std::uint8_t>(in[i]);
    return out;
}

device::ParamValue valueOf(const rows::PluginParam& p) noexcept {
    return p.real ? device::ParamValue::withReal(p.normalized, *p.real)
                  : device::ParamValue::fromNormalized(p.normalized);
}

// The project a capture is stamped with, as recording_commands compares it when the take lands:
// SQLite's resolved name of the main database.
std::string recordingIdentity(const Store& store) {
    SQLite::Statement row(store.db(),"PRAGMA database_list");
    while(row.executeStep())if(row.getColumn(1).getString()=="main")return row.getColumn(2).getString();
    return {};
}

}  // namespace

struct ScopeLease::State {
    mutable std::mutex mutex;
    std::shared_ptr<const ScopeTap> current;
    std::function<void()> release;
    bool alive = true;
};
ScopeLease::ScopeLease(std::shared_ptr<State> state) : state_(std::move(state)) {}
ScopeLease::~ScopeLease() { reset(); }
ScopeLease::ScopeLease(ScopeLease&& other) noexcept : state_(std::move(other.state_)) {}
ScopeLease& ScopeLease::operator=(ScopeLease&& other) noexcept {
    if (this != &other) { reset(); state_ = std::move(other.state_); }
    return *this;
}
void ScopeLease::reset() noexcept {
    auto state = std::move(state_);
    if (!state) return;
    std::function<void()> release;
    {
        std::lock_guard lock(state->mutex);
        release = std::move(state->release);
        state->current.reset();
        state->alive = false;
    }
    // Owner publication may fail to allocate. The consumer is already gone; leaving
    // its previous capture publication alive until the next rebuild is safe.
    if (release) try { release(); } catch (...) {}
}
ScopeLease::operator bool() const noexcept {
    if (!state_) return false;
    std::lock_guard lock(state_->mutex);
    return state_->alive;
}
std::shared_ptr<const ScopeTap> ScopeLease::tap() const {
    if (!state_) return {};
    std::lock_guard lock(state_->mutex);
    return state_->current;
}

struct Session::InputMonitors {
    // The driver lends these buffers for one logical slice. Graph processing
    // joins its workers before the driver clears or replaces the pointers.
    const float* const* input = nullptr;
    std::int32_t channels = 0;

    class Source final : public Node {
    public:
        Source(const InputMonitors& owner, const Transport& transport,
               const std::span<const std::int64_t>& recordingTracks, std::int64_t track,
               std::optional<std::array<std::int32_t, 2>> sourceChannels, std::vector<ClipPlayback::SampleRange> ranges,
               const LaunchAudioRuntime* launchAudio = nullptr)
            : owner_(owner), transport_(transport), recordingTracks_(recordingTracks), track_(track),
              channels_(sourceChannels), ranges_(std::move(ranges)), launchAudio_(launchAudio) {
            std::sort(ranges_.begin(), ranges_.end());
            std::size_t count = 0;
            for (const auto& range : ranges_) {
                if (count && range.first <= ranges_[count-1].second)
                    ranges_[count-1].second = std::max(ranges_[count-1].second, range.second);
                else
                    ranges_[count++] = range;
            }
            ranges_.resize(count);
        }
        bool hardware() const noexcept { return channels_.has_value(); }
        bool processesDouble() const noexcept override { return true; }
        const char* name() const noexcept override { return hardware() ? "hardware input monitor" : "track input monitor"; }
        void process(const NodeIo& io) noexcept override {
            if (io.wide()) copy(io, io.sidechain64, io.out64);
            else copy(io, io.sidechain, io.out);
        }
    private:
        const InputMonitors& owner_;
        const Transport& transport_;
        const std::span<const std::int64_t>& recordingTracks_;
        std::int64_t track_;
        std::optional<std::array<std::int32_t, 2>> channels_;
        std::vector<ClipPlayback::SampleRange> ranges_;
        const LaunchAudioRuntime* launchAudio_ = nullptr;

        template <class Sample>
        void copy(const NodeIo& io, const Sample* const* tapped, Sample* const* out) noexcept {
            if (!out) return;
            for (std::int32_t c = 0; c < io.channels; ++c) {
                if (!out[c]) continue;
                auto* output = out[c] + io.blockOffset;
                if (channels_) {
                    const bool mono = (*channels_)[0] == (*channels_)[1];
                    const auto channel = mono ? (*channels_)[0] : c < 2 ? (*channels_)[static_cast<std::size_t>(c)] : -1;
                    const float* source = owner_.input && channel >= 0 && channel < owner_.channels
                        ? owner_.input[channel] : nullptr;
                    if (source) std::copy_n(source + io.blockOffset, io.frames, output);
                    else std::fill_n(output, io.frames, Sample{});
                } else if (tapped && tapped[c]) {
                    std::copy_n(tapped[c] + io.blockOffset, io.frames, output);
                } else {
                    std::fill_n(output, io.frames, Sample{});
                }
            }
            if ((ranges_.empty() && !launchAudio_) || !transport_.playing())
                return;
            if (!recordingTracks_.empty()) {
                const auto* first = recordingTracks_.data();
                if (std::binary_search(first, first + recordingTracks_.size(), track_))
                    return;
            }
            const auto* begin = ranges_.data();
            const auto* end = ranges_.empty() ? begin : begin + ranges_.size();
            LaunchAudioRuntime::MonitorSpan span;
            for (std::int32_t i = io.blockOffset; i < io.blockOffset + io.frames; ++i) {
                if (launchAudio_ && i >= span.endOffset)
                    span = launchAudio_->monitorSpan(track_, i);
                if (span.state == LaunchAudioRuntime::AudioState::Silence) continue;
                bool muted = span.state == LaunchAudioRuntime::AudioState::Clip;
                if (!muted && begin != end) {
                    const auto sample = transport_.sampleAt(i);
                    const auto* after = std::upper_bound(begin, end, sample,
                        [](std::int64_t at, const ClipPlayback::SampleRange& range) { return at < range.first; });
                    muted = after != begin && sample < (after-1)->second;
                }
                if (muted)
                    for (std::int32_t c = 0; c < io.channels; ++c)
                        if (out[c]) out[c][i] = Sample{};
            }
        }
    };
    std::map<std::int64_t, std::unique_ptr<Source>> tracks;
};

struct Session::RackNodes {
    struct Branch {
        std::shared_ptr<RackActivity> activity = std::make_shared<RackActivity>();
        RackGate gate{*activity};
        StripNode strip{EventFlow::Stop, activity.get()};
    };
    // Instrument chains receive the note stream, without a hybrid track's clip audio.
    struct NotesOnly final : Node {
        void process(const NodeIo& io) noexcept override {
            for (std::int32_t c = 0; c < io.channels; ++c) {
                if (io.wide()) std::fill_n(io.out64[c] + io.blockOffset, io.frames, 0.0);
                else std::fill_n(io.out[c] + io.blockOffset, io.frames, 0.0f);
            }
        }
        bool processesDouble() const noexcept override { return true; }
        bool canProcessOnWorker() const noexcept override { return true; }
        std::int64_t tailSamples() const noexcept override { return 0; }
    } notes;
    MixNode router;
    SumNode sum;
    SumNode instrumentSum{EventFlow::Consume};
    std::shared_ptr<LiveMidiInput::Voices> liveVoices;
    StripNode stop{EventFlow::Stop};
    MixNode dryGate;
    StripNode dry;
    std::map<std::int64_t, Branch> branches;
};

struct Session::ScopeRuntime {
    struct Request { ScopeSource source; double seconds; std::shared_ptr<ScopeLease::State> state; };
    struct PortKey {
        Node::ScopePorts* ports = nullptr;
        bool output = false;
        std::uint64_t epoch = 0;
        auto operator<=>(const PortKey&) const = default;
    };
    struct Binding {
        PortKey key;
        std::shared_ptr<Node::ScopePorts> ports;
        std::shared_ptr<const void> identity;
        std::shared_ptr<ScopeTap> tap;
    };
    struct Bindings : Sequenced { std::vector<Binding> items; };
    std::map<std::uint64_t, Request> requests;
    std::map<ScopeSource, double> legacy;
    std::map<PortKey, Binding> groups;
    std::map<ScopeSource, std::shared_ptr<ScopeTap>> bySource;
    SnapshotPublisher<Bindings> publisher;
    std::unique_ptr<Bindings> deferred; // owner only; newest desired plan behind one unacknowledged publication
    bool dirty = false; // owner only; a failed demand rebuild must reconcile before deferred publication
    const Bindings* audio = nullptr; // audio only, protected by publisher's strict epoch
    std::uint64_t next = 0;

    bool awaitingAudio() const noexcept {
        return publisher.publishedSeq() > publisher.inUseSeq();
    }
    void publishOrDefer(std::unique_ptr<Bindings>& plan) {
        publisher.collect();
        if (awaitingAudio()) {
            deferred = std::move(plan);
            return;
        }
        // Any publication failure preserves both the caller's candidate and
        // the previous deferred demand. Acceptance below is nonthrowing.
        publisher.publishPrepared(plan);
        deferred.reset();
    }
    std::size_t collect() {
        const auto freed = publisher.collect();
        if (deferred && !awaitingAudio()) publisher.publishPrepared(deferred);
        return freed;
    }

    void adopt() noexcept {
        const auto* plan = publisher.peek();
        if (plan == audio) return;
        // Finish all access to the previous plan before announcing the new one.
        // Ports themselves outlive a retired Node; no graph-collection assumption.
        if (audio) for (const auto& binding : audio->items) {
            auto& port = binding.key.output ? binding.ports->output : binding.ports->input;
            port.store(nullptr, std::memory_order_release);
        }
        if (plan) for (const auto& binding : plan->items) {
            auto& port = binding.key.output ? binding.ports->output : binding.ports->input;
            port.store(binding.tap.get(), std::memory_order_release);
        }
        publisher.announce(plan);
        audio = plan;
    }
    void revoke() noexcept {
        for (auto& [id, request] : requests) {
            (void)id;
            std::lock_guard lock(request.state->mutex);
            request.state->alive = false;
            request.state->release = {};
            request.state->current.reset();
        }
        // Session destruction is after the driver stops. The last publication is
        // still protected, even if a graph holding its Node has already retired.
        if (audio) for (const auto& binding : audio->items) {
            auto& port = binding.key.output ? binding.ports->output : binding.ports->input;
            port.store(nullptr, std::memory_order_release);
        }
    }
};

struct Session::PendingLoad {
    const Store* store = nullptr;
    std::thread::id owner;
    std::optional<gesture::detail::StoreWriteStamp> stamp;
    std::uint64_t sequence = 0;
    std::vector<std::size_t> deviceRows;
    std::size_t next = 0;
    bool borrowedSnapshot = false;
    bool failed = false;
};

Session::Session()
    : midiInput_(std::make_unique<LiveMidiInput>()), midiInputCapture_(std::make_unique<MidiInputCapture>()),
      recording_(std::make_unique<AudioInputRecorder>()), gestureAudio_(makeGestureAudio()),
      endpoint_(std::make_shared<SessionEndpoint>()) {
    scopeRuntime_ = std::make_unique<ScopeRuntime>();
    endpoint_->owner_=this;
}
// One worker per Session that actually uses live Link. It also destroys
// discarded candidates, whose source workers may still be inside a read.
struct Session::LiveTempoPrime {
    struct Work {
        std::uint64_t serial = 0, sequence = 0;
        std::int64_t rebuilds = 0, tick = 0;
        std::optional<double> bpm;
        bool reset = false;
        AppliedSource source;
        std::optional<DriverClock> origin;
        std::function<void(Work&, std::stop_token)> run;
        std::shared_ptr<ClipPlayback> clips;
        std::string error;
        std::atomic<bool> cancelled{false}, done{false};
    };

    void submit() {
        std::lock_guard lock(mutex);
        current->done.store(false, std::memory_order_relaxed);
        queued = current;
        ready.notify_one();
    }

    void cancel() noexcept {
        std::lock_guard lock(mutex);
        if (!current) return;
        current->cancelled.store(true, std::memory_order_release);
        current.reset();
        ready.notify_one();
    }

    std::shared_ptr<Work> current; // owner only

private:
    void process(std::stop_token stop) {
        std::shared_ptr<Work> active;
        for (;;) {
            std::unique_lock lock(mutex);
            if (!ready.wait(lock, stop, [&] {
                    return queued || (active && active->cancelled.load(std::memory_order_acquire));
                })) return;
            auto next = std::exchange(queued, {});
            lock.unlock();
            active = std::move(next);
            if (!active || active->cancelled.load(std::memory_order_acquire)) continue;
            try { active->run(*active, stop); }
            catch (const std::exception& failure) { active->error = failure.what(); }
            catch (...) { active->error = "external tempo source preparation failed"; }
            active->done.store(true, std::memory_order_release);
        }
    }

    std::mutex mutex;
    std::condition_variable_any ready;
    std::shared_ptr<Work> queued;
    std::jthread worker{[this](std::stop_token stop) { process(stop); }};
};

Session::~Session() {
    liveTempoPrime_.reset();
    scopeRuntime_->revoke();
    endpoint_->owner_=nullptr;
    endpoint_->engineEdits_.reset();
    lifetime_.reset();
    for(const auto& client:runtimeClients_)client->sessionEnded();
    runtimeClients_.clear();
}

DeviceRuntimeToken Session::deviceRuntimeToken(std::int64_t deviceId) const {
    DeviceRuntimeToken result;
    const auto* entry=entryFor(deviceId);
    if(!entry || entry->retired || !entry->runtimeIdentity)return result;
    auto* instance=const_cast<Session*>(this)->instanceFor(deviceId);
    if(!instance)return result;
    auto data=std::make_shared<DeviceRuntimeToken::Data>();
    data->session=endpoint_;data->identity=entry->runtimeIdentity;data->instance=instance;
    data->deviceId=deviceId;data->runtimeEpoch=runtimeEpoch_;data->shapeEpoch=instance->preparationShapeEpoch();
    data->pluginRef=entry->resolvedPluginRef;data->format=entry->resolvedFormat;data->uid=entry->resolvedUid;
    result.data_=std::move(data);return result;
}

device::DeviceInstance* Session::resolveDevice(const DeviceRuntimeToken& token) noexcept {
    if(!token.data_ || token.data_->runtimeEpoch!=runtimeEpoch_)return nullptr;
    const auto owner=token.data_->session.lock();
    if(!owner || owner->get()!=this || token.data_->identity.expired())return nullptr;
    const auto* entry=entryFor(token.data_->deviceId);
    if(!entry || entry->retired || !entry->runtimeIdentity ||
       token.data_->identity.owner_before(entry->runtimeIdentity) ||
       entry->runtimeIdentity.owner_before(token.data_->identity) ||
       entry->resolvedPluginRef!=token.data_->pluginRef || entry->resolvedFormat!=token.data_->format ||
       entry->resolvedUid!=token.data_->uid)return nullptr;
    auto* instance=instanceFor(token.data_->deviceId);
    return instance==token.data_->instance && instance->preparationShapeEpoch()==token.data_->shapeEpoch?instance:nullptr;
}

bool Session::presentationReady(const AppliedSource& source,std::uint64_t sequence) const noexcept {
    if(presentationPending_)return false;
    for(const auto& client:runtimeClients_)if(!client->presentationReady(source,sequence))return false;
    return true;
}
void Session::retainRuntimeClient(std::shared_ptr<SessionRuntimeClient> client) {
    if(!client)return;
    if(std::find(runtimeClients_.begin(),runtimeClients_.end(),client)==runtimeClients_.end())
        runtimeClients_.push_back(std::move(client));
}

AudioInputRecorder& Session::recording() noexcept{return *recording_;}
bool Session::recordingStartsAfterLoop(std::int64_t insertTick,
                                       std::optional<std::int64_t> playingSample) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing || !timing->settings.loopEnabled || !timing->settings.hasLoop)
        return false;
    const auto start = playingSample ? *playingSample
                                     : timing->sampleForTick(timing->settings.songStartTicks.value_or(insertTick));
    return start >= timing->loopEnd;
}
bool Session::configureArrangementLoopRecording(AudioRecordingSpec& options, std::string& error) const {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing || !timing->settings.loopEnabled || !timing->settings.hasLoop) {
        error = "The loop brace is not ready for recording.";
        return false;
    }

    auto authored = TempoMap::fromRows(model_.tempo);
    if (timing->spec.externalTempoBpm || timing->tempo.events != authored.events) {
        error = "Loop recording needs playback to follow the project's authored tempo.";
        return false;
    }

    const auto begin = timing->loopBegin;
    const auto end = timing->loopEnd;
    const auto representable = [&](std::int64_t sample) {
        const auto tick = timing->tempo.secondsToTicks(static_cast<double>(sample) / timing->sampleRate);
        return timing->sampleForTick(tick) == sample;
    };
    if (begin < 0 || end <= begin || end > (std::int64_t{1} << 50) ||
        end != timing->punchOutSample || !representable(begin) || !representable(end)) {
        error = "Set a loop brace with a duration that can be recorded at this sample rate.";
        return false;
    }

    AudioRecordingLoop loop{begin, end};
    loop.tempo = std::make_shared<const TempoMap>(std::move(authored));
    options.loop = std::move(loop);
    return true;
}
void Session::syncInstrumentAwake(std::int64_t track) noexcept {
    if (track == 0) return;
    const auto row = std::find_if(model_.tracks.begin(), model_.tracks.end(), [track](const auto& value) {
        return value.id == track;
    });
    const bool awake = row != model_.tracks.end() && (track == selectedTrack_ || recordArmed(*row));
    for (const auto& entry : entries_) {
        if (entry.retired || entry.placeholder || entry.trackId != track) continue;
        auto& node = devices_.nodeAt(entry.hostIndex);
        node.setInstrumentAwake(awake && node.instance().eventFlow() == EventFlow::Consume);
    }
}
void Session::setSelectedTrack(std::int64_t track) noexcept {
    if (track == selectedTrack_) return;
    const auto previous = std::exchange(selectedTrack_, track);
    syncInstrumentAwake(previous);
    syncInstrumentAwake(track);
}
bool Session::setSelectionArmedTrack(std::int64_t track) {
    if (track == selectionArmedTrack_) return true;
    const auto previous = std::exchange(selectionArmedTrack_, track);
    syncInstrumentAwake(previous);
    syncInstrumentAwake(track);
    if (!loaded_ || rebuild()) return true;
    selectionArmedTrack_ = previous;
    syncInstrumentAwake(previous);
    syncInstrumentAwake(track);
    return false;
}

bool Session::startRecording(const AudioRecordingSpec& options,std::string& error) {
    if(!live_ || !formatPlayable_){error="No active audio session for recording";return false;}
    if(options.sampleRate!=spec_.sampleRate || options.maxFrames!=static_cast<std::uint32_t>(spec_.maxFrames)) {
        error="Recording format must match the active audio device";return false;
    }
    bool hasTrackTap = false;
    for(const auto& target:options.targets) {
        const auto track=std::find_if(model_.tracks.begin(),model_.tracks.end(),[&](const auto& row){return row.id==target.trackId;});
        if(track==model_.tracks.end() || !recordArmed(*track) || (track->kind!="audio" && track->kind!="midi")) {
            error="Recording target must be an armed audio or MIDI track";return false;
        }
        if (target.source == RecordingSource::MainMix && (track->kind != "audio" || spec_.channels < 2)) {
            error = "Resampling needs Main stereo and an armed audio track";
            return false;
        }
        if (target.source == RecordingSource::TrackTap || track->audioInput) {
            const auto* graph = graph_.current();
            if (target.source != RecordingSource::TrackTap || track->kind != "audio" ||
                track->frozen || frozenGroupChildren_.contains(track->id) ||
                !spec_.performanceState || spec_.offline || spec_.exporting || spec_.channels < 2 ||
                !target.trackTap || !graph ||
                graph->recordingTapFor(track->id, *target.trackTap) == kInvalidNode) {
                error = "The track's selected audio source and stereo tap must be available to record";
                return false;
            }
            hasTrackTap = true;
        }
    }
    if(!options.recoveryProjectUuid.empty() && options.sourceProject!=recordingProject_) {
        error="Recording recovery was configured for a different project";
        return false;
    }
    auto captured=options;captured.sourceProject=recordingProject_;
    captured.firstGraphGeneration = hasTrackTap ? graph_.currentGeneration() : 0;
    return recording_->start(captured,error);
}

// ---------------------------------------------------------------------------
// Lookups
// ---------------------------------------------------------------------------

const rows::PluginRef* Session::refFor(const rows::Device& row) const noexcept {
    if (!row.pluginRefId) return nullptr;
    for (const rows::PluginRef& r : model_.pluginRefs)
        if (r.id == *row.pluginRefId) return &r;
    return nullptr;
}

const Session::Entry* Session::entryFor(std::int64_t deviceId) const noexcept {
    const auto it = byId_.find(deviceId);
    return it == byId_.end() ? nullptr : &entries_[it->second];
}

device::DeviceNode* Session::nodeFor(std::int64_t deviceId) noexcept {
    const Entry* e = entryFor(deviceId);
    return e == nullptr ? nullptr : &devices_.nodeAt(e->hostIndex);
}

device::DeviceInstance* Session::instanceFor(std::int64_t deviceId) noexcept {
    const Entry* e = entryFor(deviceId);
    return e == nullptr ? nullptr : &devices_.deviceAt(e->hostIndex);
}

std::vector<device::DeviceNode*> Session::chainFor(std::int64_t trackId) {
    std::vector<device::DeviceNode*> out;
    if (trackId == 0) return out;

    // The rows arrive ordered -- chains by (track, ord), devices by (chain, ord)
    // -- so a track's chain is a walk, not a sort. Several chains directly on
    // one track is not a shape the spec describes (§6.6: ONE ordered list);
    // they are concatenated in `ord` order rather than refused, and named.
    int chainsOnTrack = 0;
    for (const rows::DeviceChain& c : model_.deviceChains) {
        if (!c.trackId || *c.trackId != trackId) continue;
        if (frozenSources_.contains(trackId))
            continue;
        ++chainsOnTrack;
        // `devices` is sorted by chainId first, so the chain's rows are one run.
        auto first = std::lower_bound(
            model_.devices.begin(), model_.devices.end(), c.id,
            [](const rows::Device& d, std::int64_t id) { return d.chainId < id; });
        for (auto it = first; it != model_.devices.end() && it->chainId == c.id; ++it) {
            const Entry* e = entryFor(it->id);
            if (e == nullptr || e->retired) continue;   // a rack, or gone
            out.push_back(&devices_.nodeAt(e->hostIndex));
        }
    }
    if (chainsOnTrack > 1) {
        const std::string note = "tracks#" + std::to_string(trackId) + ": " +
                                 std::to_string(chainsOnTrack) +
                                 " chains directly on one track; concatenated in ord order";
        if (std::find(sessionProblems_.begin(), sessionProblems_.end(), note) ==
            sessionProblems_.end())
            sessionProblems_.push_back(note);
    }
    return out;
}

std::vector<const rows::Device*> Session::trackDevices(std::int64_t track, const DeviceLayout& layout) const {
    std::vector<const rows::Device*> stages;
    if (frozenSources_.contains(track) || frozenGroupChildren_.contains(track)) return stages;
    for (const auto* chain : layout.trackChains(track)) {
        const auto devices = layout.devices(chain->id);
        stages.insert(stages.end(), devices.begin(), devices.end());
    }
    return stages;
}

Node* Session::deviceStage(const rows::Device& row, const DeviceLayout& layout) {
    if (!row.isRack) {
        const auto* entry = entryFor(row.id);
        return entry && !entry->retired ? &devices_.nodeAt(entry->hostIndex) : nullptr;
    }
    if (layout.unsupportedRack(row.id)) return nullptr;
    auto& rack = racks_[row.id];
    if (!rack) {
        rack = std::make_unique<RackNodes>();
        rackIds_.emplace(&rack->sum, row.id);
        rackIds_.emplace(&rack->instrumentSum, row.id);
    }
    // Each graph generation keeps its own immutable choice of audio boundary.
    if (row.rackKind)
        return *row.rackKind == "instrument" || *row.rackKind == "drum" ? &rack->instrumentSum : &rack->sum;
    for (const auto* branch : layout.rackChains(row.id)) {
        for (const auto* child : layout.devices(branch->id)) {
            const auto* stage = deviceStage(*child, layout);
            if (stage && stage->eventFlowAfterBypass(false) == EventFlow::Consume) return &rack->instrumentSum;
        }
    }
    return &rack->sum;
}

std::optional<RackPlacement> Session::rackPlacement(const Node& stage, const DeviceLayout& layout) {
    const auto rackId = rackIds_.find(&stage);
    if (rackId == rackIds_.end()) return std::nullopt;
    const auto* row = layout.device(rackId->second);
    if (!row || !row->isRack) return std::nullopt;
    auto& rack = *racks_.at(row->id);
    RackPlacement result;
    result.deviceId = row->id;
    result.enabled = row->enabled;
    const bool instrument = &stage == &rack.instrumentSum;
    if (instrument) result.router = &rack.notes;
    else result.router = &rack.router;
    for (const auto* chain : layout.rackChains(row->id)) {
        auto& nodes = rack.branches[chain->id];
        auto& branch = result.branches.emplace_back();
        branch.gate = &nodes.gate;
        branch.strip = &nodes.strip;
        if (row->rackKind == "drum" && chain->drum) {
            branch.chain = chain->id;
            branch.drumReturn = chain->drum->isReturn;
            branch.sends = chain->drumSends;
        }
        bool needsChoke = row->rackKind == "drum" && chain->drum && chain->drum->choke && !branch.drumReturn;
        for (const auto* device : layout.devices(chain->id)) {
            if (auto* node = deviceStage(*device, layout)) {
                branch.devices.push_back(node);
                // The first note consumer is the voice, including an instrument rack.
                if (needsChoke && node->eventFlowAfterBypass(false) == EventFlow::Consume) {
                    branch.devices.push_back(&nodes.gate.choke);
                    needsChoke = false;
                }
            }
            if (!device->isRack) {
                const auto* entry = entryFor(device->id);
                if (!entry || entry->retired || entry->placeholder || !devices_.deviceAt(entry->hostIndex).loaded())
                    result.latencyKnown = false;
            }
        }
    }
    // Only an effect forwards one copy of the notes along the aligned dry leg.
    result.branches.push_back({&rack.dryGate, {}, instrument ? &rack.stop : &rack.dry});
    return result;
}

const StripMeter* Session::rackMeter(std::int64_t rack, std::int64_t chain) const {
    if (!rackActivity(rack, chain)) return nullptr;
    return &racks_.at(rack)->branches.at(chain).strip.meter();
}

std::shared_ptr<const RackActivity> Session::rackActivity(std::int64_t rack, std::int64_t chain) const {
    const auto found = racks_.find(rack);
    if (found == racks_.end() || !deviceLayout_ || !deviceLayout_->device(rack) ||
        deviceLayout_->unsupportedRack(rack)) return {};
    const auto& branches = found->second->branches;
    const auto branch = branches.find(chain);
    if (branch == branches.end()) return {};
    for (const auto* current : deviceLayout_->rackChains(rack))
        if (current->id == chain) return branch->second.activity;
    return {};
}

std::vector<RackControl> Session::rackControls(const rows::Model& model) {
    std::vector<RackControl> controls;
    std::optional<DeviceLayout> candidate;
    if (&model != &model_) candidate.emplace(model);
    const auto& layout = candidate ? *candidate : *deviceLayout_;
    for (const auto& row : model.devices) {
        if (!row.isRack || !layout.trackOf(row.id)) continue;
        const auto* stage = deviceStage(row, layout);
        if (!stage) continue;
        auto& rack = *racks_.at(row.id);
        const auto kind = row.rackKind == "drum" ? rack::RackKind::Drum
            : stage->eventFlow() == EventFlow::Consume ? rack::RackKind::Instrument : rack::RackKind::AudioEffect;
        int selector = 0;
        for (const auto& param : model.pluginParams) {
            if (param.deviceId == row.id && param.paramId == "chain_selector" && std::isfinite(param.normalized)) {
                selector = static_cast<int>(std::lround(std::clamp(param.normalized, 0.0, 1.0) * 127));
                break;
            }
        }
        const auto chains = layout.rackChains(row.id);
        const auto isReturn = [kind](const auto* chain) {
            return kind == rack::RackKind::Drum && chain->drum && chain->drum->isReturn;
        };
        const bool solo = std::ranges::any_of(chains, [&](const auto* chain) { return !isReturn(chain) && chain->soloed; });
        const bool soloReturn = std::ranges::any_of(chains, [&](const auto* chain) { return isReturn(chain) && chain->soloed; });
        for (const auto* chain : chains) {
            auto& branch = rack.branches[chain->id];
            RackGateSettings settings{chain->zones, kind, rack::FadeLaw::Inclusive, selector, row.enabled};
            if (kind == rack::RackKind::Drum) {
                // A drum branch listens to its Receive key, never the zone editor.
                settings.zones = {};
                settings.drum = chain->drum;
                settings.enabled = row.enabled && chain->drum.has_value();
                if (settings.enabled && chain->drum->choke) {
                    for (const auto* other : chains) {
                        if (!other->drum || !other->drum->receive || other->drum->choke != chain->drum->choke ||
                            other->drum->receive == chain->drum->receive) continue;
                        const auto key = *other->drum->receive;
                        if (key >= 0 && key < 128) settings.chokeKeys[static_cast<std::size_t>(key)] = true;
                    }
                }
            }
            StripControlImage image;
            const bool groupSolo = isReturn(chain) ? soloReturn : solo;
            image.audible = settings.enabled && !chain->muted && (!groupSolo || chain->soloed);
            image.config.volumeDb = chain->volumeDb;
            image.config.pan = chain->pan;
            // A hard selector edge lets a delay or reverb decay. A fade edge
            // attenuates that chain's output all the way to silence.
            const auto& zone = settings.zones.selector;
            if (const auto position = rack::zoneWeight(zone, selector, settings.law)) {
                // Only the selector shapes the output. Key and velocity scale
                // each note linearly in RackGate. Keep unity exact here.
                if (*position < 1.0)
                    image.config.volumeDb += 20.0 * std::log10(std::sin(*position * std::numbers::pi / 2.0));
            } else if (!zone || rack::beyondFade(zone, selector)) {
                image.audible = false;
            }
            settings.audible = image.audible;
            controls.push_back({&branch.strip, image, &branch.gate, settings});
        }
        controls.push_back({&rack.dry, StripControlImage{{}, !row.enabled || chains.empty()}});
    }
    return controls;
}

// ---------------------------------------------------------------------------
// Resolving rows into instances
// ---------------------------------------------------------------------------

std::unique_ptr<device::DeviceInstance> Session::makePlaceholder(
    const Store& store, const rows::Device& row, const rows::PluginRef* ref) {
    device::DeviceIdentity id;
    if (ref != nullptr) {
        id.format = ref->format;
        id.uid = ref->uid;
        id.name = ref->name;
        id.vendor = ref->vendor;
        id.version = ref->version;
    } else {
        id.format = "unknown";
        id.name = row.name;
    }
    auto m = std::make_unique<device::MissingDevice>(id);

    // SPEC §7.1 rule 3: the parameters are the answers a placeholder gives, so
    // an automation lane bound to one still reads a value and a save writes
    // the same mirror back out.
    for (const rows::PluginParam& p : model_.pluginParams) {
        if (p.deviceId != row.id) continue;
        device::ParamDescriptor d;
        d.id = p.paramId;
        d.name = p.name;
        d.unit = p.unit;
        d.flags = static_cast<std::uint32_t>(p.flags);
        d.domain = p.real ? device::ParamDomain::Real : device::ParamDomain::Normalized;
        m->addParam(std::move(d), valueOf(p));
    }

    // Rule 1: the state, byte for byte. A blob the project does not hold is a
    // problem with a name, not an empty state -- saving would otherwise write
    // a row whose hash points at nothing, which is how a corrupt project
    // becomes a corrupt project that validates.
    for (const rows::PluginState& s : model_.pluginState) {
        if (s.deviceId != row.id) continue;
        const auto bytes = store.getStateBlob(s.hash);
        if (!bytes) {
            sessionProblems_.push_back(deviceRef(row) + ": state '" + s.role +
                                       "' names blob " + s.hash +
                                       ", which the project does not hold");
            continue;
        }
        m->keepState(s.role, toU8(*bytes));
    }
    return m;
}

void Session::restoreState(const Store& store, const rows::Device& row,
                           device::DeviceInstance& inst) {
    // State first, then every mirror row the plugin does not already hold
    // (ADR-0142, replacing ADR-0122's "the mirror only when no state
    // loaded"). A chunk is now written when the plugin signals, not only at
    // save, so a knob turned after a preset is a row NEWER than the chunk --
    // and skipping the rows lost it. The other way round cannot happen: a
    // snapshot rewrites every row of its device to match (param_ops.hpp,
    // decision 7), so a row that differs from the loaded chunk is an edit
    // made after it. A row the chunk already agrees with is not pushed,
    // which is what keeps this from fighting a plugin whose parameters are
    // derived from its chunk (a sampler's zone count, a modular's patch).
    bool any = false;
    for (const rows::PluginState& s : model_.pluginState) {
        if (s.deviceId != row.id) continue;
        const auto bytes = store.getStateBlob(s.hash);
        if (!bytes) {
            sessionProblems_.push_back(deviceRef(row) + ": state '" + s.role +
                                       "' names blob " + s.hash +
                                       ", which the project does not hold");
            continue;
        }
        if (inst.loadState(s.role, toU8(*bytes))) {
            ++stats_.statesLoaded;
            any = true;
        } else {
            sessionProblems_.push_back(deviceRef(row) + ": the plugin refused its '" +
                                       s.role + "' state");
        }
    }
    for (const rows::PluginParam& p : model_.pluginParams) {
        if (p.deviceId != row.id) continue;
        if (inst.listeningOnlyParam(p.paramId)) continue;
        auto want = valueOf(p);
        if (p.paramId == "1" && inst.identity().format == "internal" &&
            inst.identity().uid == "org.adidaw.builtin.auto-filter") {
            const double type = std::round(p.real.value_or(p.normalized * 9));
            want = device::ParamValue::withReal(type / 10, type);
        }
        if (any && std::fabs(inst.getParam(p.paramId).normalized - want.normalized) <= 1e-6) {
            ++stats_.paramsMatched;
            continue;
        }
        if (inst.setParam(p.paramId, want)) ++stats_.paramsApplied;
    }
}

void Session::resolveOne(const Store& store, const rows::Device& row,
                         std::unique_ptr<device::DeviceInstance> preloaded) {
    const auto track = deviceLayout_->trackOf(row.id);
    if (!track) {
        const auto note = deviceRef(row) + ": invalid chain ownership; not realised";
        if (std::find(sessionProblems_.begin(), sessionProblems_.end(), note) == sessionProblems_.end())
            sessionProblems_.push_back(note);
        ++stats_.skipped;
        return;
    }
    if (deviceLayout_->unsupportedRack(row.id)) {
        ++stats_.skipped;
        return;
    }
    if (row.isRack) {
        (void)deviceStage(row, *deviceLayout_);
        return;
    }

    const rows::PluginRef* ref = refFor(row);
    Entry e;
    e.deviceId = row.id;
    e.runtimeIdentity=std::make_shared<const int>(0);
    e.resolvedPluginRef = row.pluginRefId;
    e.resolvedRemoteHost = row.remoteHostId;
    if(ref!=nullptr) {e.resolvedFormat=ref->format;e.resolvedUid=ref->uid;}
    e.trackId = *track;
    e.name = !row.name.empty() ? row.name
           : (ref != nullptr && !ref->name.empty()) ? ref->name
           : "devices#" + std::to_string(row.id);

    std::unique_ptr<device::DeviceInstance> inst = std::move(preloaded);
    std::string err;
    if (inst != nullptr) {
        // SC-318: a placeholder's plug-in the loader has just provided.
    } else if (ref == nullptr) {
        err = "no plugin reference";
    } else if (!loader_) {
        err = "no device loader";
    } else {
        DeviceRequest rq;
        rq.device = &row;
        rq.ref = ref;
        rq.sampleRate = spec_.sampleRate;
        rq.maxFrames = spec_.maxFrames;
        rq.channels = spec_.channels;
        rq.exporting = spec_.exporting;
        rq.offline = spec_.offline || spec_.exporting;
        rq.project = &store;
        if (rq.offline) {
            // SC-479: a render's separate plug-in instance and samples may
            // not fit in memory. Keep the device name in the diagnostic.
            try {
                inst = loader_(rq, err);
            } catch (const std::bad_alloc &) {
                const auto purpose = rq.exporting ? "the export" : "this offline render";
                throw std::runtime_error(e.name + ": there is not enough memory to load it for " + purpose);
            }
        } else {
            inst = loader_(rq, err);
        }
        if (inst == nullptr && err.empty()) err = "the loader returned nothing";
    }

    if (inst == nullptr) {
        e.placeholder = true;
        e.error = err;
        inst = makePlaceholder(store, row, ref);
        ++stats_.placeholders;
    } else {
        if (row.remoteHostId && !err.empty()) sessionProblems_.push_back(deviceRef(row) + ": " + err);
        inst->setOffline(spec_.offline || spec_.exporting);
        try {
            restoreState(store, row, *inst);
        } catch (const std::bad_alloc &) {
            if (!spec_.offline && !spec_.exporting) throw;
            throw std::runtime_error(e.name + ": there is not enough memory to restore its plug-in state");
        }
        ++stats_.loaded;
        syncRoute(e, *inst);
    }

    // UNPLACED (track 0): the session places from the rows -- decision 1.
    device::DeviceNode& node = devices_.add(std::move(inst), e.name, /*trackId=*/0);
    node.setProcessingDeviceId(row.id);
    node.setBypassed(e.placeholder || !row.enabled);
    node.setAlwaysProcess(row.alwaysProcess);
    e.hostIndex = devices_.deviceCount() - 1;
    byId_[row.id] = entries_.size();
    entries_.push_back(std::move(e));
}

void Session::resolveNewRows(const Store& store) {
    for (const rows::Device& row : model_.devices) {
        if (parkedDevice(row))
            continue;
        const auto mapped = byId_.find(row.id);
        if (mapped == byId_.end() || deviceLayout_->unsupportedRack(row.id)) {
            resolveOne(store, row);
            continue;
        }

        // Plug-in references are ordered by ID. The reference row itself can
        // be replaced within the same journal step as the device.
        const rows::PluginRef* ref = nullptr;
        if (row.pluginRefId) {
            const auto found = std::lower_bound(
                model_.pluginRefs.begin(), model_.pluginRefs.end(), *row.pluginRefId,
                [](const rows::PluginRef& candidate, std::int64_t id) { return candidate.id < id; });
            if (found != model_.pluginRefs.end() && found->id == *row.pluginRefId)
                ref = &*found;
        }
        const auto compatible = [&](const Entry& candidate) {
            return candidate.deviceId == row.id && candidate.resolvedPluginRef == row.pluginRefId &&
                candidate.resolvedRemoteHost == row.remoteHostId &&
                (ref ? candidate.resolvedFormat == ref->format && candidate.resolvedUid == ref->uid
                     : candidate.resolvedFormat.empty() && candidate.resolvedUid.empty());
        };

        const auto previousIndex = mapped->second;
        const auto retireDisplaced = [&] {
            // The numeric row remains present, so retireDepartedRows cannot
            // distinguish these incarnations. Reacquire after a fresh load,
            // which can grow entries_.
            auto& previous = entries_[previousIndex];
            if (!previous.retired) {
                previous.retired = true;
                previous.trackId = 0;
                ++stats_.retired;
            }
        };

        auto index = previousIndex;
        if (!compatible(entries_[index])) {
            const auto retained = std::find_if(entries_.rbegin(), entries_.rend(), compatible);
            if (retained == entries_.rend()) {
                resolveOne(store, row);
                retireDisplaced();
                continue;
            }
            index = static_cast<std::size_t>(retained.base() - entries_.begin() - 1);
        }

        Entry& entry = entries_[index];
        if (entry.retired && entry.parked) {
            // Unfreeze restores saved state instead of old voices and delays.
            resolveOne(store, row);
            retireDisplaced();
            continue;
        }
        if (index != previousIndex)
            retireDisplaced();
        if (entry.retired) {
            // Undo and Redo revive the retained state for the restored identity.
            entry.retired = false;
            --stats_.retired;
        }
        mapped->second = index;
    }
    // A newly opened Session prepares its first graph straight after
    // resolving the devices. Give those preparations the saved key intent.
    if (!live_) syncFlags();
}

std::size_t Session::retryPlaceholders(const Store& store) {
    if (!loaded_ || !loader_ || audio::onAudioThread) return 0;
    std::size_t woke = 0;
    bool reasonChanged = false;
    for (const rows::Device& row : model_.devices) {
        if (parkedDevice(row)) continue;
        const auto mapped = byId_.find(row.id);
        if (mapped == byId_.end()) continue;
        const std::size_t previous = mapped->second;
        if (!entries_[previous].placeholder || entries_[previous].retired) continue;
        const rows::PluginRef* ref = refFor(row);
        if (ref == nullptr) continue;
        DeviceRequest rq;
        rq.device = &row;
        rq.ref = ref;
        rq.sampleRate = spec_.sampleRate;
        rq.maxFrames = spec_.maxFrames;
        rq.channels = spec_.channels;
        rq.exporting = spec_.exporting;
        rq.offline = spec_.offline || spec_.exporting;
        rq.project = &store;
        std::string err;
        auto inst = loader_(rq, err);
        if (inst == nullptr) {
            if (!err.empty() && entries_[previous].error != err) {
                entries_[previous].error = std::move(err);
                reasonChanged = true;
            }
            continue;
        }
        resolveOne(store, row, std::move(inst));
        Entry& old = entries_[previous];  // resolveOne may have grown entries_
        old.retired = true;
        old.trackId = 0;
        ++stats_.retired;
        --stats_.placeholders;
        ++woke;
    }
    if (woke != 0) {
        syncFlags();
        (void)rebuild();
    } else if (reasonChanged) refreshProblems();
    return woke;
}

void Session::retireDepartedRows() {
    for (Entry& e : entries_) {
        if (e.retired) continue;
        const bool present =
            std::any_of(model_.devices.begin(), model_.devices.end(),
                        [&](const rows::Device &d) {
                            return d.id == e.deviceId && !d.isRack && deviceLayout_->trackOf(d.id) &&
                                   !deviceLayout_->unsupportedRack(d.id) && !parkedDevice(d);
                        });
        if (present) continue;
        for (const auto &row : model_.devices)
            if (row.id == e.deviceId)
                e.parked = parkedDevice(row);
        e.retired = true;
        e.trackId = 0;
        ++stats_.retired;
    }
}

void Session::syncFlags() {
    std::set<std::int64_t> keyed;
    for(const auto& route:model_.routing)
        if(route.enabled && route.kind=="sidechain" && route.dstKind=="device")keyed.insert(route.dstId);
    std::erase_if(sidechainListen_, [&](std::int64_t id) { return !keyed.contains(id); });
    std::map<std::int64_t, std::vector<std::uint32_t>> listeners;
    for (const auto& track : model_.tracks)
        if (track.audioInput && track.audioInput->tap == Tap::PluginOutput && !track.frozen)
            listeners[track.audioInput->sourceDevice].push_back(track.audioInput->outputIndex);
    std::set<std::int64_t> awakeTracks;
    for (const auto& track : model_.tracks)
        if (track.id == selectedTrack_ || recordArmed(track)) awakeTracks.insert(track.id);
    for (Entry& e : entries_) {
        if (e.retired) continue;
        for (const rows::Device& d : model_.devices) {
            if (d.id != e.deviceId) continue;
            device::DeviceNode& node = devices_.nodeAt(e.hostIndex);
            // DeviceNode publishes these switches atomically; the graph
            // samples bypass once per block before choosing delayed dry/DSP.
            const bool bypassed = e.placeholder || !d.enabled;
            if (node.bypassed() != bypassed) node.setBypassed(bypassed);
            if (node.alwaysProcess() != d.alwaysProcess) node.setAlwaysProcess(d.alwaysProcess);
            node.setOfflineRender(spec_.offline || spec_.exporting);
            node.setSidechainListen(!e.placeholder && keyed.contains(d.id) && sidechainListen_.contains(d.id));
            e.trackId = deviceLayout_->trackOf(d.id).value_or(0);
            node.setInstrumentAwake(!e.placeholder && awakeTracks.contains(e.trackId) &&
                                    node.instance().eventFlow() == EventFlow::Consume);
            if (!e.placeholder) {
                const auto outputs = listeners.find(e.deviceId);
                node.instance().configureOutputs(outputs == listeners.end() ? std::span<const std::uint32_t>{}
                                                                           : std::span<const std::uint32_t>{outputs->second});
                syncRoute(e, node.instance());
                if(!node.instance().configureSidechain(keyed.contains(e.deviceId))) {
                    const auto problem="devices#"+std::to_string(e.deviceId)+": key input is unavailable";
                    if(std::find(sessionProblems_.begin(),sessionProblems_.end(),problem)==sessionProblems_.end())
                        sessionProblems_.push_back(problem);
                }
            }
            break;
        }
    }
}

void Session::syncRoute(Entry& e, device::DeviceInstance& inst) {
    const auto zone = model_.deviceMpeZones.find(e.deviceId);
    const auto requested = zone != model_.deviceMpeZones.end() ? std::optional{zone->second} : std::nullopt;
    if (requested != e.mpeZone) {
        e.mpeZone = requested;
        if (!inst.setMpeOutputZone(requested.value_or(MpeOutputZone{})) && requested)
            sessionProblems_.push_back("devices#" + std::to_string(e.deviceId) + " (" + e.name +
                                       "): this plug-in cannot use the saved MPE zone. The setting is kept.");
    }

    // ADR-0146, ADR-0149: the project's route, and only the project's. The
    // application registry chose it once, when the device was inserted; a
    // session never asks the registry again, or a project would play
    // differently on a machine whose registry says otherwise (ADR-0134 d7).
    engine::RouteChoice want = engine::RouteChoice::Auto;
    for (const rows::DeviceRoute& r : model_.deviceRoutes) {
        if (r.deviceId != e.deviceId) continue;
        bool known = false;
        want = engine::routeChoiceFromName(r.route, &known);
        if (!known)
            sessionProblems_.push_back("devices#" + std::to_string(e.deviceId) + " (" + e.name +
                                       "): route '" + r.route + "' is not one this build knows; played as Auto");
        break;
    }
    if (static_cast<std::uint8_t>(want) == e.route) return;
    e.route = static_cast<std::uint8_t>(want);
    if (inst.setExpressionRoute(want)) {
        if (want != engine::RouteChoice::Auto) ++stats_.routesApplied;
        return;
    }
    if (want == engine::RouteChoice::Auto) return;   // nothing was asked of it
    ++stats_.routesRefused;
    sessionProblems_.push_back("devices#" + std::to_string(e.deviceId) + " (" + e.name +
                               "): the project plays it on route '" +
                               std::string(engine::routeChoiceName(want)) +
                               "', which this device cannot take; the row is kept");
}

// ---------------------------------------------------------------------------
// The graph
// ---------------------------------------------------------------------------

struct Session::MidiTrackNode final : MidiTrackSend {
    MidiTrackNode(const StripNode& source, rows::MidiTrackOutput output)
        : MidiTrackSend(output), strip(source) {}

    const StripNode& strip;
    std::shared_ptr<LiveMidiInput::Voices> liveVoices;
    bool processesDouble() const noexcept override { return true; }
    const char* name() const noexcept override { return "MIDI To track"; }
    void release() override { count = 0; pedal = false; }

    void process(const NodeIo& io) noexcept override {
        for (int c = 0; c < io.channels; ++c) {
            if (io.wide()) std::fill_n(io.out64[c] + io.blockOffset, io.frames, 0.);
            else std::fill_n(io.out[c] + io.blockOffset, io.frames, 0.f);
        }
        if (!io.noteOutput) return;
        const auto channel = static_cast<std::uint8_t>(route.channel - 1);
        auto& out = io.noteOutput->events;
        const auto owner = io.noteOutput->owner;
        auto it = io.events.begin();
        for (auto frame = io.blockOffset; frame < io.blockOffset + io.frames;) {
            const auto run = strip.midiAudibleRun(io, frame);
            if (!run.audible) {
                if (pedal && out.push({frame, EventType::Controller, channel, 0, 0, 64, 0.})) pedal = false;
                while (count) {
                    const auto& held = voices[count - 1];
                    if (!out.push({frame, EventType::NoteOff, channel, held.key, held.id, owner, 0.})) break;
                    --count;
                }
            }
            for (; it != io.events.end() && it->frame < run.endFrame; ++it) {
                if (!run.audible || !isNoteStream(it->type)) continue;
                auto e = *it;
                e.channel = channel;
                if (e.type == EventType::Controller) {
                    // The controller token belongs to the original source channel.
                    e.noteId = 0;
                    if (out.push(e) && e.paramId == 64) pedal = e.value >= 0.5;
                } else if (e.type == EventType::ProgramChange) {
                    (void)out.push(e);
                } else if (e.type == EventType::NoteOn) {
                    e.paramId = owner;
                    if (count < voices.size() && out.push(e))
                        voices[count++] = {e.noteId, e.dim, it->channel};
                } else {
                    for (std::size_t i = 0; i < count; ++i) {
                        const auto& voice = voices[i];
                        if (voice.id != e.noteId || (!voice.id && (voice.key != e.dim || voice.channel != it->channel)))
                            continue;
                        if (e.type == EventType::NoteOff) {
                            e.paramId = owner;
                            if (out.push(e)) voices[i] = voices[--count];
                        } else {
                            (void)out.push(e);
                        }
                        break;
                    }
                }
            }
            frame = run.endFrame;
        }
    }
private:
    struct Voice { std::uint64_t id; std::uint16_t key; std::uint8_t channel; };
    std::array<Voice, HeldNotes::kCapacity> voices{};
    std::size_t count = 0;
    bool pedal = false;
};

struct Session::MidiHardwareNode final : Node {
    MidiHardwareNode(Session& owner, const StripNode& strip, std::int64_t track, rows::MidiOutput route,
                     std::uint64_t serial, bool wireEnabled)
        : owner_(owner), strip_(strip), track_(track), route_(std::move(route)), port_(midiPortKey(route_.port)),
          serial_(serial), wireEnabled_(wireEnabled) {
        if (wireEnabled_ && route_.mpeZone)
            mpe_ = std::make_unique<MpeRuntime>(*route_.mpeZone);
    }

    EventFlow eventFlow() const noexcept override { return EventFlow::Consume; }
    bool processesDouble() const noexcept override { return true; }
    const char* name() const noexcept override { return "MIDI hardware output"; }

    void process(const NodeIo& io) noexcept override {
        if (io.wide()) copyAudio(io.in64, io.out64, io.channels, io.blockOffset, io.frames);
        else copyAudio(io.in, io.out, io.channels, io.blockOffset, io.frames);
        sendMidi(io);
    }

    // The graph can sleep after notes end even while a hardware pedal is held.
    void silenceTaps(const NodeIo& io) noexcept override { sendMidi(io); }

    const rows::MidiOutput& route() const noexcept { return route_; }
    const StripNode& strip() const noexcept { return strip_; }
    std::uint64_t serial() const noexcept { return serial_; }
    bool wireEnabled() const noexcept { return wireEnabled_; }
    // Only the owner accesses this reference. Each prepared input route
    // retains its own shared reference for audio-thread use.
    std::shared_ptr<LiveMidiInput::Voices> liveVoices;

private:
    void sendMidi(const NodeIo& io) noexcept {
        const auto* sink = owner_.midiHardwareSink_;
        if (!wireEnabled_ || !sink || !sink->send || io.exporting || (!releasePending_ && io.events.empty())) return;
        const auto now = owner_.midiHardwareStreamSample_;
        const auto blockEnd = io.blockOffset + io.frames;
        auto event = io.events.begin();
        const auto eventsEnd = io.events.end();
        for (auto frame = io.blockOffset; frame < blockEnd;) {
            const auto run = strip_.midiAudibleRun(io, frame);
            if (!run.audible && releasePending_) {
                sink->send(sink->context, port_, track_, now + frame, kMidiHardwareRelease);
                releasePending_ = false;
                if (mpe_) mpe_->epoch.reset();
            }
            if (mpe_) {
                const auto first = event;
                while (event != eventsEnd && event->frame < run.endFrame) ++event;
                if (run.audible && first != event)
                    processMpe(*sink, {first, static_cast<std::int32_t>(event - first)}, frame, now);
            } else {
                for (; event != eventsEnd && event->frame < run.endFrame; ++event) {
                    if (!run.audible) continue;
                    if (const auto word = midiHardwareWord(*event, route_.channel); word != 0) {
                        sink->send(sink->context, port_, track_, now + event->frame, word);
                        releasePending_ = true;
                    }
                }
            }
            if (event == eventsEnd && !releasePending_) break;
            frame = run.endFrame;
        }
    }

    struct MpeRuntime {
        explicit MpeRuntime(MpeOutputZone zone) { router.configureHardwareZone(zone); }
        MpeRouter router;
        std::array<MpeOut, 4096> scratch{};
        std::optional<std::uint32_t> epoch;
    };

    void processMpe(const MidiHardwareSink& sink, EventSpan events, std::int32_t frame, std::int64_t now) noexcept {
        if (!sink.configureZone || !sink.epoch)
            return;
        auto& state = *mpe_;
        const auto epoch = sink.epoch(sink.context);
        const bool configure = state.epoch != epoch;
        if (configure)
            state.router.reset();
        MpeOutList out(state.scratch.data(), static_cast<std::int32_t>(state.scratch.size()));
        state.router.route(events.first, events.count, frame, out);
        if (out.dropped() != 0) {
            // This track's transfer lost events. Release it without resetting
            // healthy routes on other hardware outputs.
            sink.send(sink.context, port_, track_, now + frame, kMidiHardwareRelease);
            state.epoch.reset();
            releasePending_ = false;
            return;
        }
        releasePending_ = true;
        if (configure) {
            const auto zone = *route_.mpeZone;
            sink.configureZone(sink.context, port_, track_, now + frame, zone.upper, zone.memberCount);
            state.epoch = epoch;
        }
        for (const auto& message : out) {
            std::array<std::uint8_t, 3> bytes{};
            if (encodeMpeMidi1(message, bytes) != 0) {
                const auto word = 0x20000000u | (std::uint32_t{bytes[0]} << 16) |
                                  (std::uint32_t{bytes[1]} << 8) | bytes[2];
                sink.send(sink.context, port_, track_, now + message.frame, word);
            }
        }
    }

    template<class Sample>
    static void copyAudio(const Sample* const* input, Sample* const* output,
                          std::int32_t channels, std::int32_t offset, std::int32_t frames) noexcept {
        for (std::int32_t channel = 0; channel < channels; ++channel) {
            if (input && input[channel])
                std::copy_n(input[channel] + offset, frames, output[channel] + offset);
            else
                std::fill_n(output[channel] + offset, frames, Sample{});
        }
    }

    Session& owner_;
    const StripNode& strip_;
    std::int64_t track_;
    rows::MidiOutput route_;
    std::uint64_t port_;
    std::uint64_t serial_;
    bool releasePending_ = false;
    bool wireEnabled_;
    std::unique_ptr<MpeRuntime> mpe_;
};

void Session::attach(std::shared_ptr<const TimingView> timing) {
    device::DeviceHost::RebuildSpec rs;
    rs.transportState=timing;
    rs.model = [this] { return &model_; };
    if (!frozenGroupChildren_.empty())
        rs.transformPlan = [this](GraphPlan &plan) {
            std::set<std::int64_t> roots;
            for (const auto &source : frozenSources_)
                roots.insert(source.first);
            freeze::pruneGroupPlan(plan, frozenGroupChildren_, roots);
        };
    rs.channels = spec_.channels;
    rs.sampleRate = spec_.sampleRate;
    rs.maxFrames = spec_.maxFrames;
    rs.devicesFor = [this, timing](std::int64_t trackId) { return graphTrackChain(trackId, *timing, *deviceLayout_); };
    rs.rackFor = [this](const Node& stage) { return rackPlacement(stage, *deviceLayout_); };
    rs.keyTapFor = [this](std::int64_t track,Tap tap)->std::optional<Node*> {
        return tapFor(track,tap);
    };
    rs.keyDeviceFor = [this](std::int64_t device)->Node* {
        const auto* entry=entryFor(device);auto* instance=instanceFor(device);
        if(!entry || entry->retired || entry->parked || entry->placeholder || !instance ||
           !instance->loaded() || instance->sidechainInputChannels()<=0)return nullptr;
        return nodeFor(device);
    };
    // ADR-0203 d3: a send leaves its track at its tap and plays through the
    // node the strips keep for its row, then, into a summing group, through
    // the channel half the summing keeps for it (ADR-0174). A Post send's
    // node plays the strip's gain itself, without its solo (SendNode), so it
    // reads where a Pre send does, after the effects: a track soloed away
    // then still reaches a soloed return.
    rs.tapFor = [this](std::int64_t trackId, Tap tap) {
        return tapFor(trackId, tap == Tap::PostFader ? Tap::PostFx : tap);
    };
    rs.sendFor = [this](std::int64_t routingId) -> Node* { return strips_.sendFor(routingId); };
    rs.drumSendFor = [this](std::int64_t sendId) -> Node* { return strips_.drumSendFor(sendId); };
    rs.sendTailFor = [this](std::int64_t routingId) { return summing_.sendTailFor(routingId); };
    // A return's send into itself ends in its loop's writer, and the loop's
    // reader feeds the return a block later (Live's feedback loop).
    rs.feedbackFor = [this](std::int64_t routingId) {
        FeedbackLoop* loop = strips_.loopFor(routingId);
        return loop == nullptr ? FeedbackNodes{} : FeedbackNodes{&loop->writer(), &loop->reader()};
    };
    rs.trackInputMonitorFor = [timing](std::int64_t track) { return timing->inputMonitorSource(track, false); };
    rs.sourcesFor = playbackSources(clips(), midi_.get(), std::move(timing));
    rs.physicalOutputs = spec_.performanceState && !spec_.offline && !spec_.exporting;
    rs.monitors=cueMonitor_.points([this](std::int64_t id,Tap tap){return tapFor(id,tap);});
    devices_.attachHost(graph_, std::move(rs));
}

SourceFn Session::playbackSources(ClipPlayback* clipSource, MidiClips* midiSource,
                                  std::shared_ptr<const TimingView> timing) {
    return [this, clipSource, midiSource, timing=std::move(timing)](std::int64_t id) {
        auto nodes = sources_ && !frozenSources_.contains(id) ? sources_(id) : std::vector<Node *>{};
        if (auto* monitor = timing->inputMonitorSource(id, true)) nodes.push_back(monitor);
        if (clipSource) {
            const auto frozen = frozenSources_.find(id);
            auto audio = clipSource->sourcesFor(frozen == frozenSources_.end() ? id : frozen->second.first);
            nodes.insert(nodes.end(), audio.begin(), audio.end());
        }
        if (midiSource) {
            auto notes = midiSource->sourcesFor(id);
            nodes.insert(nodes.end(), notes.begin(), notes.end());
        }
        return nodes;
    };
}

bool Session::validateRouting(const rows::Model& candidate,std::string& error, bool keyCyclesOnly) {
    RealizeOptions options;options.channels=spec_.channels;
    DeviceLayout layout(candidate);
    options.devicesFor=[this,&layout](std::int64_t track){return trackChain(track,layout);};
    options.rackFor=[this,&layout](const Node& node){return rackPlacement(node,layout);};
    options.keyTapFor=[this,&layout](std::int64_t track,Tap tap)->std::optional<Node*> {
        return tapFor(track,tap,layout);
    };
    options.keyDeviceFor=[this](std::int64_t device)->Node* {
        const auto* e=entryFor(device);auto* i=instanceFor(device);
        return e && !e->retired && !e->parked && !e->placeholder && i && i->loaded() && i->sidechainInputChannels()>0?nodeFor(device):nullptr;
    };
    options.tapFor=[this,&layout](std::int64_t track,Tap tap){return tapFor(track,tap==Tap::PostFader?Tap::PostFx:tap,layout);};
    // Probe a candidate send before it has a live node.
    std::map<std::int64_t, MixNode> sendProbes, inputProbes;
    options.trackInputMonitorFor = [&](std::int64_t id) -> Node* { return &inputProbes.try_emplace(id).first->second; };
    std::map<std::int64_t, std::array<MixNode, 2>> loopProbes;
    options.sendFor = [&](std::int64_t id) -> Node* {
        if (auto* send = strips_.sendFor(id)) return send;
        return &sendProbes.try_emplace(id).first->second;
    };
    options.sendTailFor=[this](std::int64_t id){return summing_.sendTailFor(id);};
    options.feedbackFor = [&](std::int64_t id) {
        if (auto* loop = strips_.loopFor(id)) return FeedbackNodes{&loop->writer(), &loop->reader()};
        auto& nodes = loopProbes.try_emplace(id).first->second;
        return FeedbackNodes{&nodes[0], &nodes[1]};
    };
    auto draft=realize(planGraph(candidate),options);
    if (keyCyclesOnly) {
        if (draft->cyclicKeys().empty()) return true;
        layout = DeviceLayout(model_); // A move also changes which nodes each track contains.
        const auto baseline = realize(planGraph(model_), options);
        const auto& previous = baseline->cyclicKeys();
        for (const auto id : draft->cyclicKeys()) {
            if (std::find(previous.begin(), previous.end(), id) == previous.end()) {
                error = "That edit would feed a sidechain back into its own source. Change the sidechain first.";
                return false;
            }
        }
        return true;
    }
    if(!draft->ok()){error=draft->error();return false;}
    if(!draft->problems().empty()) {
        const auto baseline=realize(planGraph(model_),options);
        for(const auto& problem:draft->problems())
            if(std::find(baseline->problems().begin(),baseline->problems().end(),problem)==baseline->problems().end()) {
                error=problem;return false;
            }
    }
    if(!draft->graph().validateTopology()){error=draft->graph().error();return false;}
    return true;
}

Node* Session::TimingView::inputMonitorSource(std::int64_t track, bool hardware) const noexcept {
    if (!inputMonitors) return nullptr;
    const auto found = inputMonitors->tracks.find(track);
    return found == inputMonitors->tracks.end() || found->second->hardware() != hardware ? nullptr : found->second.get();
}

bool Session::sceneTempoBanksFit(const TempoMap& clock) const noexcept {
    if (!sceneTempoBanks_ || sceneTempoBanks_->periods.empty()) return false;
    const auto& periods = sceneTempoBanks_->periods;
    for (std::size_t i = 0; i < periods.size(); ++i) {
        const auto& period = periods[i];
        const auto next = i+1 < periods.size() ? periods[i+1].posTicks : std::numeric_limits<std::int64_t>::max();
        if (clock.bpmAt(period.posTicks) != period.bpm || std::ranges::any_of(clock.events,[&](const TempoEvent& event) {
                return event.posTicks > period.posTicks && event.posTicks < next && event.bpm != period.bpm;
            })) return false;
    }
    return true;
}

std::vector<LaunchTempoBank> Session::prepareSceneTempoBanks(const TimingView& timing, const rows::Model& model) {
    auto periods = std::span<const TempoEvent>{sceneTempoBanks_->periods};
    const auto* previous = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!previous || previous->sampleRate != timing.sampleRate || previous->spec.channels != timing.spec.channels ||
        previous->spec.maxFrames != timing.spec.maxFrames)
        throw std::runtime_error("a prepared Session tempo handover needs its original audio format");
    const bool reuse = previous->launchAudio && previous->launchSource &&
        sameLaunchSource(*previous->launchSource,*clipProject_);
    if (!reuse && sceneClockPending())
        throw std::runtime_error("a Session scene clock needs its current launch source image");
    // Rebuilding the prepared banks still tolerates known unavailable cells.
    // A new cell or one that previously played must have PCM in each bank.
    std::set<std::pair<std::int64_t,std::int64_t>> unavailable;
    if (previous->launchAudio) {
        const auto& lastBank = previous->launchAudio->mediaAt(std::numeric_limits<std::int64_t>::max());
        for (const auto& slot : lastBank->view().slots)
            if (slot.clip != 0 && !lastBank->clip(slot.clip)) unavailable.emplace(slot.track,slot.clip);
    }
    const auto rate = static_cast<std::uint32_t>(timing.sampleRate);
    const auto channels = static_cast<std::uint16_t>(timing.spec.channels);
    auto budget = kSessionResidentPcmBudget;
    auto diagnostics = model.slotProblems;
    std::map<double,std::shared_ptr<const LaunchAudioProject>> prepared;
    const auto prepareBank = [&](const TempoEvent& period) -> const std::shared_ptr<const LaunchAudioProject>& {
        auto& bank = prepared[period.bpm];
        if (!bank) {
            if (reuse) bank = previous->launchAudio->bankAtTempo(period.bpm);
            // A native Warp source uses absolute timeline frames. A flattened
            // period clock is suitable only for fixed source projections.
            if (bank && std::ranges::any_of(bank->view().slots,[&](const LaunchSlot& slot) {
                    const auto* pcm = bank->clip(slot.clip);
                    return pcm && (pcm->followsTempo() || pcm->hasGroove());
                })) bank.reset();
            if (!bank) {
                const TempoMap clock{{{0,period.bpm,0}}};
                bank = prepareStoredLaunchHistoryBank(*clipProject_,clock,rate,channels,timing.spec.maxFrames,
                    storedLaunchIncarnation_,diagnostics,budget);
            }
            if (!bank || bank->residentBytes() > budget || std::ranges::any_of(model.slotClips,[&](const rows::Clip& clip) {
                    return clip.kind == "audio" && !clip.muted && !bank->clip(clip.id) &&
                        !unavailable.contains({clip.trackId,clip.id});
                })) throw std::runtime_error("cannot prepare the complete Session media banks within the resident audio budget");
            if (bank->view().tracks.size() > kMaximumStoredLaunchTracks)
                throw std::runtime_error("Session launch track capacity exceeded");
            budget -= bank->residentBytes();
        }
        return bank;
    };
    // An ordinary RAM Off refresh needs only the preceding and current page
    // banks. Probe the current bank before preparing any earlier periods.
    if (periods.size() > 2 && !sceneClockPending() && prepareBank(periods.back())->hasPagedAudio())
        periods = periods.last(2);
    std::vector<LaunchTempoBank> result;
    result.reserve(periods.size());
    for (std::size_t i = 0; i < periods.size(); ++i) {
        const auto& period = periods[i];
        const auto sample = i == 0 ? 0 : timing.sampleForTick(period.posTicks);
        if ((!result.empty() && sample <= result.back().startSample) || sample == std::numeric_limits<std::int64_t>::max())
            throw std::runtime_error("Session tempo bank boundaries need distinct samples");
        const auto& bank = prepareBank(period);
        if (periods.size() > 2 && bank->hasPagedAudio())
            throw std::runtime_error("retained Session tempo history needs resident audio banks");
        result.push_back({sample,bank});
    }
    if (sceneClockPending() && result.size() >= 2 && periods.back().posTicks == preparedScene_->tick) {
        const auto& before = *result[result.size()-2].media;
        const auto& after = *result.back().media;
        const auto from = before.view();
        const auto to = after.view();
        for (const auto& clip : model.slotClips) {
            if (clip.kind != "audio" || clip.muted || !retainsTrack(from,clip.trackId,preparedScene_->scene))
                continue;
            const auto oldSlot = std::ranges::find(from.slots,clip.id,&LaunchSlot::clip);
            if (oldSlot == from.slots.end())
                throw std::runtime_error("a retained Session clip needs a prepared source window");
            if (!sameNativeOneShotWindow(before,*oldSlot,after,sceneCell(to,clip.trackId,oldSlot->scene)))
                throw std::runtime_error("a retained Session clip needs the same native frame window across tempo banks");
        }
    }
    if (!launchFilesCurrent(*clipProject_))
        throw std::runtime_error("Session media changed during tempo bank preparation");
    return result;
}

void Session::prepareLaunchAudio(TimingView& timing, const rows::Model& model, ClipPlayback& clips) {
    if (!timing.spec.performanceState || timing.spec.exporting || !launchAudioDriver_)
        return;
    launchAudioDriver_->collectSourceEdit();
    auto project = timing.spec.launchAudio;
    std::vector<LaunchTempoBank> banks;
    std::shared_ptr<const LaunchAudioProject> beforeClock;
    std::int64_t clockSample = 0;
    const auto* prior = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    bool sameBankSources = false;
    if (!project && clipProject_ && storedLaunchIncarnation_ != 0 && sceneTempoBanksFit(timing.tempo)) {
        banks = prepareSceneTempoBanks(timing,model);
        project = banks.back().media;
        timing.launchSource = clipProject_;
        sameBankSources = prior && prior->launchSource && sameStoredLaunchSources(*prior->launchSource,*clipProject_);
    } else if (!project && clipProject_ && storedLaunchIncarnation_ != 0) {
        if (sceneTempoBanks_ && !sceneTempoBanks_->periods.empty() && sceneClockPending())
            throw std::runtime_error("a committed Session scene needs its prepared tempo map");
        const auto rate = static_cast<std::uint32_t>(timing.sampleRate);
        const auto channels = static_cast<std::uint16_t>(timing.spec.channels);
        std::optional<double> preparedBpm;
        std::span<const std::int64_t> warmWarpClips;
        auto budget = kSessionResidentPcmBudget;
        if (sceneTempoBanks_ && sceneTempoBanks_->before &&
            timing.tempo.bpmAt(sceneTempoBanks_->tick) == sceneTempoBanks_->bpm &&
            std::ranges::none_of(timing.tempo.events, [&](const TempoEvent& event) {
                return event.posTicks > sceneTempoBanks_->tick && event.bpm != sceneTempoBanks_->bpm;
            })) {
            beforeClock = sceneTempoBanks_->before;
            if (!beforeClock->supportsRate(timing.sampleRate) || channels != storedLaunchChannels_ ||
                timing.spec.maxFrames != storedLaunchBlockFrames_)
                throw std::runtime_error("a prepared Session tempo handover needs its original audio format");
            clockSample = timing.sampleForTick(sceneTempoBanks_->tick);
            preparedBpm = sceneTempoBanks_->bpm;
            warmWarpClips = sceneTempoBanks_->warmWarpClips;
            budget -= beforeClock->residentBytes();
        }
        const auto hasCompatibleFormat = [&](const TimingView* clock) {
            return clock && clock->session == this && clock->launchAudio && clock->launchSource &&
                clock->launchAudio->incarnation() == storedLaunchIncarnation_ &&
                clock->sampleRate == timing.sampleRate && clock->spec.channels == timing.spec.channels &&
                clock->spec.maxFrames == timing.spec.maxFrames;
        };
        const auto* adopted = dynamic_cast<const TimingView*>(graph_.adoptedTransportState());
        const bool priorCompatible = hasCompatibleFormat(prior);
        const bool adoptedCompatible = hasCompatibleFormat(adopted);
        timing.protectCompatiblePinnedPages = priorCompatible || adoptedCompatible;
        sameBankSources = priorCompatible &&
            sameStoredLaunchSources(*prior->launchSource,*clipProject_);
        const bool pinnedLegato = beforeClock && sceneClockPending() && preparedScene_->tempoBpm > 0 &&
            sceneTempoBanks_->tick == preparedScene_->tick && std::ranges::any_of(beforeClock->view().slots,[&](const LaunchSlot& slot) {
                return pinnedLegatoTarget(slot,preparedScene_->scene) ||
                    retainedPinnedLegatoLoop(slot,beforeClock->view().slots,preparedScene_->scene);
            });
        // The driver may replace its outgoing run before the scene bar.
        // Each publication while the cut is pending must keep the same
        // saved sources as the publication that admitted the scene.
        if (pinnedLegato && !sameBankSources)
            throw std::runtime_error("a pinned Session Legato scene needs unchanged saved source audio and gain");
        if (storedLaunchSource_ != clipProject_ || rate != storedLaunchRate_ || channels != storedLaunchChannels_ ||
            storedLaunchBlockFrames_ != timing.spec.maxFrames || storedLaunchTempo_ != timing.tempo.events ||
            storedLaunchPreparedBpm_ != preparedBpm || !std::ranges::equal(storedLaunchWarmWarpClips_,warmWarpClips)) {
            auto diagnostics = model.slotProblems;
            const bool hasPriorBank = (storedLaunchProject_ && storedLaunchProject_->incarnation() == storedLaunchIncarnation_) ||
                (prior && prior->launchAudio && prior->launchAudio->incarnation() == storedLaunchIncarnation_);
            // A superseded publication can have a different clock from the
            // one still rendering. Prepare an ordinary replacement against
            // the driver's exact clock, including a restoration of that clock.
            const bool sameAdoptedTempo = adoptedCompatible && adopted->tempo.events == timing.tempo.events;
            timing.preparedPinnedRestart = sameAdoptedTempo && !primeExternalAt_;
            const auto* reuse = sameAdoptedTempo ? adopted : (priorCompatible ? prior : nullptr);
            const auto priorPinnedPages = reuse
                ? StoredLaunchPageReuse{reuse->launchSource.get(),
                    reuse->launchAudio->mediaAt(std::numeric_limits<std::int64_t>::max()).get()}
                : StoredLaunchPageReuse{};
            auto prepared = prepareStoredLaunchProject(*clipProject_, timing.tempo, rate, channels, timing.spec.maxFrames,
                storedLaunchIncarnation_, diagnostics, budget, preparedBpm, warmWarpClips, priorPinnedPages,
                !hasPriorBank || (adoptedCompatible && !primeExternalAt_));
            if (prepared && prepared->view().tracks.size() > kMaximumStoredLaunchTracks)
                throw std::runtime_error("Session launch track capacity exceeded");
            if (beforeClock) {
                if (!prepared) throw std::runtime_error("cannot prepare the Session media bank at the scene tempo");
                for (const auto& slot : prepared->view().slots)
                    if (beforeClock->clip(slot.clip) && !prepared->clip(slot.clip))
                        throw std::runtime_error("Session clips#" + std::to_string(slot.clip) +
                                                 ": cannot prepare media at the scene tempo");
            }
            storedLaunchTempo_ = timing.tempo.events;
            storedLaunchPreparedBpm_ = preparedBpm;
            storedLaunchWarmWarpClips_.assign(warmWarpClips.begin(),warmWarpClips.end());
            storedLaunchSource_ = clipProject_;
            storedLaunchRate_ = rate;
            storedLaunchChannels_ = channels;
            storedLaunchBlockFrames_ = timing.spec.maxFrames;
            storedLaunchProject_ = std::move(prepared);
            launchProblems_ = std::move(diagnostics);
        } else if (priorCompatible && prior->preparedPinnedRestart &&
                   prior->launchAudio->mediaAt(std::numeric_limits<std::int64_t>::max()) == storedLaunchProject_) {
            timing.preparedPinnedRestart = true;
        }
        if (pinnedLegato) {
            const bool adoptedBefore = adoptedCompatible &&
                adopted->launchAudio->mediaAt(clockSample - 1) == beforeClock;
            const auto before = beforeClock->view().slots;
            const auto after = storedLaunchProject_ ? storedLaunchProject_->view().slots : std::span<const LaunchSlot>{};
            for (const auto& target : before) {
                const bool retained = retainedPinnedLegatoLoop(target,before,preparedScene_->scene);
                if (!retained && !pinnedLegatoTarget(target,preparedScene_->scene)) continue;
                for (const auto& oldSlot : before) {
                    if (!oldSlot.clip || oldSlot.track != target.track || (retained && oldSlot.clip != target.clip)) continue;
                    const auto newSlot = std::ranges::find(after,oldSlot.clip,&LaunchSlot::clip);
                    const auto* oldAudio = beforeClock->clip(oldSlot.clip);
                    const auto* newAudio = storedLaunchProject_ ? storedLaunchProject_->clip(oldSlot.clip) : nullptr;
                    const bool samePhysical = newSlot != after.end() && samePhysicalWindow(oldSlot,*newSlot) &&
                        hasReadyPhysicalSource(oldAudio,oldSlot) && hasReadyPhysicalSource(newAudio,*newSlot) &&
                        oldAudio->pageReader() == newAudio->pageReader();
                    const bool sameWarp = !retained && newSlot != after.end() &&
                        sameNativeWarpWindow(oldAudio,oldSlot,newAudio,*newSlot);
                    const bool samePrepared = !retained && newSlot != after.end() &&
                        samePreparedWarpWindow(oldAudio,oldSlot,newAudio,*newSlot);
                    if (!samePhysical && !sameWarp && !samePrepared)
                        throw std::runtime_error("a pinned Session Legato scene needs unchanged outgoing source windows");
                    if (samePrepared && !adoptedBefore)
                        throw std::runtime_error("a pinned Session Legato prepared Warp scene waits for the adopted outgoing bank");
                    // An unadopted replacement pager may only have pages
                    // around Start and Loop Begin.
                    if (sameWarp && oldAudio->usesPages() && !adoptedBefore && !oldAudio->allWarpPhasesPrimed())
                        throw std::runtime_error("a pinned Session Legato scene waits for the adopted outgoing bank");
                    if (oldSlot.clip == target.clip) {
                        const bool hasSceneSlot = retained
                            ? retainedPinnedLegatoLoop(*newSlot,after,preparedScene_->scene)
                            : pinnedLegatoTarget(*newSlot,preparedScene_->scene);
                        if (!hasSceneSlot || !hasCompletePhysicalWindow(*storedLaunchProject_,*newSlot))
                            throw std::runtime_error("a pinned Session Legato scene needs the clip's complete physical window");
                    }
                }
            }
        }
        project = storedLaunchProject_;
        if (launchFilesCurrent(*clipProject_)) timing.launchSource = clipProject_;
    }
    const bool timedScenePending = preparedScene_ && preparedScene_->token > launchAudioDriver_->performedSceneToken();
    if (!project || !project->supportsRate(timing.sampleRate) || (!project->stored() &&
        std::ranges::any_of(timing.tempo.events, [&](const TempoEvent& event) { return event.bpm != project->bpm(); }))) {
        if (timedScenePending) throw std::runtime_error("a committed Session scene needs its prepared project");
        return;
    }
    std::vector<std::int64_t> tracks;
    for (const auto id : project->view().tracks) {
        const auto track = std::find_if(model.tracks.begin(), model.tracks.end(),
            [id](const rows::Track& row) { return row.id == id; });
        if (track == model.tracks.end()) continue;
        const bool audio = track->kind == "audio";
        const bool midi = track->kind == "midi" || track->kind == "instrument";
        if ((audio || midi) && track->monitorMode != 1 && !track->frozen &&
             !frozenGroupChildren_.contains(id) && !frozenSources_.contains(id))
            tracks.push_back(id);
    }
    std::uint64_t gainRevision = 0;
    if (prior && prior->launchAudio && prior->launchAudio->incarnation() == project->incarnation()) {
        const auto& priorProject = prior->launchAudio->mediaAt(std::numeric_limits<std::int64_t>::max());
        // A retimed generation gets fresh page and tail identities. Carry
        // the gain baseline for an identical bank, its outgoing clock bank,
        // or a reprojection of the same stored audio, settings and driver format.
        // The gain driver clears the multiplier when the launch run changes.
        if (project == priorProject || beforeClock == priorProject || sameBankSources)
            gainRevision = prior->launchAudio->gainRevision();
    }
    if (banks.empty()) {
        timing.launchAudio = std::make_shared<LaunchAudioRuntime>(project, tracks, timing.spec.maxFrames, beforeClock,
                                                                 clockSample, gainRevision, launchAudioDriver_.get());
    } else {
        timing.launchAudio = std::make_shared<LaunchAudioRuntime>(project, tracks, timing.spec.maxFrames, std::move(banks),
                                                                 gainRevision, launchAudioDriver_.get());
    }
    timing.outerTempo = timing.spec.externalTempoBpm.has_value() && !sceneTempoActive_ &&
        !(timedScenePending && preparedScene_->tempoBpm > 0);
    if (prior && prior->session == this && prior->followClock && prior->launchAudio &&
        prior->launchAudio->incarnation() == project->incarnation() &&
        prior->spec.maxFrames == timing.spec.maxFrames && prior->sampleRate == timing.sampleRate &&
        prior->spec.externalTempoBpm == timing.spec.externalTempoBpm &&
        prior->tempo.events == timing.tempo.events)
        timing.followClock = prior->followClock;
    else if (project->followPlayer() && project->followPlayer()->hasSceneFollows())
        timing.followClock = std::make_shared<SceneFollowClock>(timing.spec.maxFrames);
    if (timedScenePending) {
        if (!timing.launchAudio->hasScene(preparedScene_->scene))
            throw std::runtime_error("a committed Session scene must remain available until launch");
        timing.preparedScene = preparedScene_;
    }
    for (const auto id : tracks) {
        const bool createAudioSource = !project->isMidiTrack(id) ||
            std::ranges::any_of(project->view().slots, [&](const LaunchSlot& slot) {
                return slot.track == id && (project->clip(slot.clip) || (beforeClock && beforeClock->clip(slot.clip)));
            });
        clips.attachLaunchAudio(id, timing.launchAudio, createAudioSource, clips_.get());
    }
}

void Session::prepareInputMonitors(TimingView& timing, const rows::Model& model, ClipPlayback& clips) {
    const bool render = !timing.spec.performanceState || timing.spec.exporting;
    for (const auto& track : model.tracks) {
        if (render && (!track.audioInput || track.audioInput->tap != Tap::PluginOutput)) continue;
        if (!inputMonitorEligible(track)) continue;
        const bool inputOnly = track.monitorMode == 1;
        const bool armed = recordArmed(track);
        const bool armedAuto = track.monitorMode == 2 && armed;
        const bool armedOff = track.monitorMode == 0 && armed;
        // SC-245: suppress the old clip only over the captured samples.
        // Monitor Off never adds the live input, even inside the punch.
        if (armedAuto || armedOff)
            clips.muteWhileRecording(track.id, recordingAudioTracks_);
        if (!inputOnly && !armedAuto) continue;
        if (inputOnly) clips.useMonitoredInput(track.id);
        const auto binding = monitorInputs_.find(track.id);
        if (!track.audioInput && binding == monitorInputs_.end()) continue;
        const auto channels = track.audioInput ? std::nullopt
            : std::optional<std::array<std::int32_t, 2>>{binding->second};
        if (!timing.inputMonitors) timing.inputMonitors = std::make_shared<InputMonitors>();
        auto ranges = armedAuto ? clips.arrangementRanges(track.id) : std::vector<ClipPlayback::SampleRange>{};
        timing.inputMonitors->tracks.emplace(track.id, std::make_unique<InputMonitors::Source>(
            *timing.inputMonitors, transport_, recordingAudioTracks_, track.id, channels, std::move(ranges),
            armedAuto ? timing.launchAudio.get() : nullptr));
    }
}

std::vector<Node*> Session::trackChain(std::int64_t trackId) {
    if (!deviceLayout_) return {};
    return trackChain(trackId, *deviceLayout_);
}

std::vector<Node*> Session::trackChain(std::int64_t trackId, const DeviceLayout& layout) {
    std::vector<Node*> nodes;
    // ADR-0174: a summing group's buss half is first, right after its sum.
    if (!frozenSources_.contains(trackId))
        if (Node *buss = summing_.headFor(trackId))
            nodes.push_back(buss);
    if (const auto frozen = frozenSources_.find(trackId); frozen != frozenSources_.end()) {
        auto wet = clips_->sourcesFor(frozen->second.second);
        nodes.insert(nodes.end(), wet.begin(), wet.end());
        if (StripNode *strip = strips_.stripFor(trackId))
            nodes.push_back(strip);
        if (Node *channel = summing_.tailFor(trackId))
            nodes.push_back(channel);
        return nodes;
    }
    std::vector<Node*> chain;
    std::size_t firstAudio = 0;
    for (const auto* row : trackDevices(trackId, layout)) {
        if (auto* stage = deviceStage(*row, layout)) {
            chain.push_back(stage);
            if (stage->eventFlow() == EventFlow::Consume)
                firstAudio = chain.size();
        }
    }
    for (std::size_t i = 0; i <= chain.size(); ++i) {
        if (i == firstAudio) {
            const auto gain = inputGains_.find(trackId);
            if (gain != inputGains_.end()) nodes.push_back(gain->second.get());
        }
        if (i < chain.size()) nodes.push_back(chain[i]);
    }
    // ADR-0163: the strip is the last node of every chain, after the
    // devices, so whatever the track feeds takes its output.
    if (StripNode* strip = strips_.stripFor(trackId)) nodes.push_back(strip);
    // ADR-0174: and a child of a summing group leaves through its
    // channel half, after the strip, on its way into the group's sum.
    if (Node* channel = summing_.tailFor(trackId)) nodes.push_back(channel);
    return nodes;
}

Node* Session::tapFor(std::int64_t trackId, Tap tap) {
    return deviceLayout_ ? tapFor(trackId, tap, *deviceLayout_) : nullptr;
}

Node* Session::tapFor(std::int64_t trackId, Tap tap, const DeviceLayout& layout) {
    StripNode* strip = strips_.stripFor(trackId);
    const std::vector<Node*> nodes = trackChain(trackId, layout);
    std::size_t at = nodes.size();   // the strip's place
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i] == strip) at = i;
    switch (tap) {
        case Tap::PluginOutput: return nullptr; // needs the device and port as well
        case Tap::Tail:
            return nodes.empty() ? nullptr : nodes.back();
        case Tap::PostFader:
        case Tap::PostMixer:
            // The console encoder after the strip belongs only to the
            // main edge into its summing bus (ADR-0174).
            return strip;
        case Tap::PostFx:
            return at > 0 && at <= nodes.size() ? nodes[at - 1] : nullptr;
        case Tap::PreFx: {
            if (frozenSources_.contains(trackId))
                return nullptr;
            // After the instrument, before the first audio effect: the last
            // node that plays the track's notes, or what comes before them.
            Node* last = summing_.headFor(trackId);
            for (const auto* row : trackDevices(trackId, layout)) {
                auto* node = deviceStage(*row, layout);
                if (node && node->eventFlow() == EventFlow::Consume)
                    last = node;
            }
            return last;
        }
    }
    return strip;
}

std::optional<OfflineOutput> Session::offlineOutput(std::int64_t trackId, OfflineTap point) {
    if (point != OfflineTap::PreFader && point != OfflineTap::PostFader)
        return std::nullopt;
    return offlineTapOutput(trackId, point == OfflineTap::PreFader ? Tap::PostFx : Tap::PostFader);
}
std::optional<OfflineOutput> Session::offlineTapOutput(std::int64_t trackId, Tap point) {
    if (point != Tap::PreFx && point != Tap::PostFx && point != Tap::PostFader && point != Tap::PostMixer &&
        point != Tap::Tail)
        return std::nullopt;
    const auto track = std::find_if(model_.tracks.begin(), model_.tracks.end(),
                                    [trackId](const rows::Track &row) { return row.id == trackId; });
    if (track == model_.tracks.end() ||
        (track->kind != "audio" && track->kind != "midi" && track->kind != "instrument" &&
         track->kind != "group" && track->kind != "return" && track->kind != "master"))
        return std::nullopt;
    auto *realized = graph_.current();
    if (!realized)
        return std::nullopt;
    auto &graph = realized->graph();
    Node *node = tapFor(trackId, point);
    const NodeId id = node ? graph.find(*node) : realized->inputFor(trackId);
    const auto latency = graph.offlineOutputLatencyOf(id);
    if (!latency)
        return std::nullopt;
    return OfflineOutput{id, *latency};
}
std::optional<OfflineSourceInfo> Session::offlineSourceInfo(std::int64_t trackId) {
    if (frozenSources_.contains(trackId) || !offlineTapOutput(trackId, Tap::PostFx))
        return std::nullopt;
    const auto& layout = *deviceLayout_;
    const auto chain = trackDevices(trackId, layout);
    std::size_t prefix = 0;
    for (std::size_t i = 0; i < chain.size(); ++i) {
        const auto& row = *chain[i];
        auto* stage = deviceStage(row, layout);
        if (stage && stage->eventFlow() == EventFlow::Consume)
            prefix = i + 1;
    }
    OfflineSourceInfo info;
    info.track = trackId;
    const auto collect = [&](auto&& self, const rows::Device& row, bool beforeFx) -> bool {
        if (row.isRack) {
            for (const auto* branch : layout.rackChains(row.id)) {
                for (const auto* leaf : layout.devices(branch->id)) {
                    if (!self(self, *leaf, beforeFx)) return false;
                }
            }
            return true;
        }
        const auto* entry = entryFor(row.id);
        if (!entry || entry->retired || entry->placeholder) return false;
        const auto& instance = devices_.deviceAt(entry->hostIndex);
        if (!instance.loaded()) return false;
        info.devices.push_back({row.id, instance.identity()});
        if (beforeFx) info.prefixDevices.push_back(row.id);
        return true;
    };
    for (std::size_t i = 0; i < chain.size(); ++i) {
        if (!collect(collect, *chain[i], i < prefix)) return std::nullopt;
    }
    return info;
}

std::vector<Node*> Session::graphTrackChain(std::int64_t track, const TimingView& timing,
                                             const DeviceLayout& layout) {
    auto chain = trackChain(track, layout);
    Node* destination = nullptr;
    if (const auto output = timing.midiHardware.find(track); output != timing.midiHardware.end())
        destination = output->second.get();
    else if (const auto internal = timing.midiTracks.find(track); internal != timing.midiTracks.end())
        destination = internal->second.get();
    if (destination) {
        const auto stopsMidi = std::find_if(chain.begin(), chain.end(),
            [](const Node* node) { return node->eventFlow() != EventFlow::Through; });
        chain.insert(stopsMidi, destination);
    }
    return chain;
}

std::pair<std::vector<Node*>, bool> Session::trackEventPath(std::int64_t track, const DeviceLayout& layout,
                                                            bool routed) {
    std::vector<Node*> path;
    const auto append = [&](auto&& self, Node& node) -> bool {
        if (auto rack = rackPlacement(node, layout)) {
            path.push_back(rack->router);
            // Branch order changes the audio sum's summation order, but the
            // same branches still own the same MIDI voices across a reorder.
            std::ranges::sort(rack->branches, std::less<const Node*>{}, &RackBranch::gate);
            for (const auto& branch : rack->branches) {
                path.push_back(branch.gate);
                for (auto* child : branch.devices) {
                    if (!self(self, *child)) break;
                }
            }
        }
        path.push_back(&node);
        return node.eventFlow() == EventFlow::Through;
    };
    for (const auto* row : trackDevices(track, layout)) {
        if (auto* stage = deviceStage(*row, layout)) {
            if (routed && stage->eventFlow() != EventFlow::Through) break;
            if (!append(append, *stage)) return {std::move(path), false};
        }
    }
    return {std::move(path), true};
}

DeviceChainFn Session::eventPathFor(const rows::Model& model, const TimingView& timing) {
    const DeviceLayout layout(model);
    auto plan = planGraph(model);
    std::vector<std::pair<std::vector<Node*>, bool>> trackPaths;
    trackPaths.reserve(plan.nodes.size());
    for (const auto& track : plan.nodes)
        trackPaths.push_back(trackEventPath(track.trackId, layout,
            timing.midiHardware.contains(track.trackId) || timing.midiTracks.contains(track.trackId)));
    return [&timing, plan = std::move(plan), trackPaths = std::move(trackPaths)](std::int64_t track) {
        std::vector<Node*> result;
        const auto start = plan.indexOf(track);
        if (!start) return result;
        std::vector<bool> visited(plan.nodes.size(), false);
        std::vector<std::size_t> pending{*start};
        for (std::size_t at = 0; at < pending.size(); ++at) {
            const auto index = pending[at];
            if (visited[index]) continue;
            visited[index] = true;
            if (plan.nodes[index].kind == PlannedKind::Vca) continue;
            const auto trackId = plan.nodes[index].trackId;
            MidiHardwareNode* output = nullptr;
            if (const auto found = timing.midiHardware.find(trackId); found != timing.midiHardware.end())
                output = found->second.get();
            const auto& [path, through] = trackPaths[index];
            result.insert(result.end(), path.begin(), path.end());
            if (!through) continue;
            if (output) {
                result.push_back(output);
                continue;
            }
            if (const auto internal = timing.midiTracks.find(trackId); internal != timing.midiTracks.end()) {
                result.push_back(internal->second.get());
                if (const auto target = plan.indexOf(internal->second->route.destination))
                    pending.push_back(*target);
                continue;
            }
            // Sends stop notes and sidechains carry only audio. An
            // unconsumed main path can reach more than one instrument;
            // retain every destination identity, never its later audio FX.
            for (const auto& edge : plan.edges)
                if (edge.from == index && edge.to < plan.nodes.size() &&
                    edge.bus == Bus::Main && edge.routingId == 0 && !edge.feedback)
                    pending.push_back(edge.to);
        }
        return result;
    };
}

void Session::prepareMidiHardware(TimingView& timing, const rows::Model& model, const TimingView* previous) {
    struct Candidate {
        const rows::MidiOutput& route;
        const StripNode& strip;
    };
    std::map<std::int64_t, Candidate> candidates;
    for (const auto& route : model.routing) {
        if (!route.enabled || !route.midiOutput || candidates.contains(route.srcId)) continue;
        const auto track = std::find_if(model.tracks.begin(), model.tracks.end(),
            [&](const rows::Track& row) { return row.id == route.srcId; });
        if (track == model.tracks.end() || (track->kind != "midi" && track->kind != "instrument") ||
            track->frozen || frozenGroupChildren_.contains(track->id)) continue;
        if (const auto* strip = strips_.stripFor(track->id))
            candidates.emplace(track->id, Candidate{*route.midiOutput, *strip});
    }

    // Zone ranges include their manager. Ordinary routes retain their selected
    // channels and may share one. A conflicting staged MPE route stays silent.
    std::map<std::string_view, std::uint32_t> reserved;
    if (std::ranges::any_of(candidates, [](const auto& item) { return item.second.route.mpeZone.has_value(); }))
        for (const auto& entry : candidates) {
            const auto& route = entry.second.route;
            if (!route.mpeZone && route.channel >= 1 && route.channel <= 16)
                reserved[route.port] |= std::uint32_t{1} << static_cast<unsigned>(route.channel - 1);
        }
    for (const auto& [track, candidate] : candidates) {
        const auto& [route, strip] = candidate;
        bool wireEnabled = true;
        if (const auto zone = route.mpeZone) {
            wireEnabled = zone->valid();
            if (wireEnabled) {
                const auto members = static_cast<unsigned>(zone->memberCount);
                const auto contiguous = (std::uint32_t{1} << (members + 1)) - 1;
                const auto mask = zone->upper ? contiguous << (15 - members) : contiguous;
                auto& occupied = reserved[route.port];
                wireEnabled = (occupied & mask) == 0;
                if (wireEnabled) occupied |= mask;
            }
        }
        std::shared_ptr<MidiHardwareNode> output;
        if (previous) {
            const auto found = previous->midiHardware.find(track);
            if (found != previous->midiHardware.end() && found->second->route() == route &&
                &found->second->strip() == &strip && found->second->wireEnabled() == wireEnabled)
                output = found->second;
        }
        if (!output)
            output = std::make_shared<MidiHardwareNode>(*this, strip, track, route,
                                                        ++midiHardwareNodeSerial_, wireEnabled);
        timing.midiHardware.emplace(track, std::move(output));
    }
    for (const auto& track : model.tracks) {
        if (!track.midiTrackOutput || track.frozen || frozenGroupChildren_.contains(track.id) ||
            timing.midiHardware.contains(track.id)) continue;
        const auto* strip = strips_.stripFor(track.id);
        if (!strip) continue;
        auto& internal = timing.midiTracks[track.id];
        if (previous) {
            const auto found = previous->midiTracks.find(track.id);
            if (found != previous->midiTracks.end() && found->second->route == *track.midiTrackOutput &&
                &found->second->strip == strip)
                internal = found->second;
        }
        if (!internal) internal = std::make_shared<MidiTrackNode>(*strip, *track.midiTrackOutput);
    }
    if (timing.midiHardware.empty()) return;

    // Reused nodes keep their sounding voices through an unrelated rebuild.
    // A new node may replace one that has sent notes even when its wire
    // address is the same (for example a removed and restored track).
    auto key = std::uint64_t{14695981039346656037ull};
    constexpr std::uint64_t prime = 1099511628211ull;
    for (const auto& [track, output] : timing.midiHardware) {
        key = (key ^ static_cast<std::uint64_t>(track)) * prime;
        key = (key ^ output->serial()) * prime;
    }
    timing.midiHardwareRouting = key != 0 ? key : 1;
}

void Session::prepareMidiInput(TimingView& timing, const rows::Model& model, MidiClips& clips) {
    if (!timing.spec.performanceState || timing.spec.exporting) return;
    const DeviceLayout layout(model);
    struct Target {
        std::int64_t track;
        std::span<const MidiMonitorRange> blockedRanges;
        MidiInputFilter filter;
        std::int64_t playGrid;
        std::int64_t playForgiveness;
        ControllerLayout layout;
        Node* effect = nullptr;
    };
    std::map<const Node*, Target> monitored;
    const auto setTarget = [&clips](LiveMidiInput::Route& route, const Target& target) {
        route.monitorTrack = target.track;
        route.filter = target.filter;
        route.playGrid = target.playGrid;
        route.playForgiveness = target.playForgiveness;
        route.layout = target.layout;
        if (!target.blockedRanges.empty()) {
            route.blockedRanges.assign(target.blockedRanges.begin(), target.blockedRanges.end());
            route.authoredPitchChase = clips.pitchChaseFor(target.track);
        }
    };
    const auto firstMidiEffect = [this](std::int64_t track, Node* output) {
        const auto chain = chainFor(track);
        return !chain.empty() && chain.front()->eventFlow() == EventFlow::Through ? chain.front() : output;
    };
    // A retained route still has the raw keys and note IDs. Send the final
    // releases through the same note processors even after monitoring ends.
    const auto inputFor = [&](std::int64_t deviceId, Node* fallback, const Target* target) -> Node* {
        if (target) return target->effect ? target->effect : fallback;
        const auto track = layout.trackOf(deviceId).value_or(0);
        if (track <= 0) return fallback;
        for (const auto* row : trackDevices(track, layout)) {
            auto* stage = deviceStage(*row, layout);
            if (!stage) continue;
            if (stage->eventFlow() == EventFlow::Consume) break;
            const auto* deviceNode = dynamic_cast<const device::DeviceNode*>(stage);
            if (deviceNode && deviceNode->instance().producesNotes()) return stage;
        }
        return fallback;
    };
    decltype(midiHistories_) histories;
    const bool validPlayRate = std::isfinite(timing.sampleRate) && timing.sampleRate >= 1 &&
                               timing.sampleRate <= std::numeric_limits<std::uint32_t>::max();
    for (const auto& track : model.tracks) {
        const bool midi = track.kind == "midi" || track.kind == "instrument";
        const bool armed = recordArmed(track);
        // SC-245: silence old MIDI clips during replace recording on Monitor Auto and Off.
        if (midi && armed && (track.monitorMode == 0 || track.monitorMode == 2))
            clips.muteWhileRecording(track.id, recordingMidiReplaceTracks_);
        const auto filter = midi ? midiInputFilter(track.inputRef) : MidiInputFilter{};
        if (midi && !track.locked && !track.frozen && !frozenGroupChildren_.contains(track.id) &&
            (armed || track.monitorMode == 1) && timing.sampleRate >= 8000 && timing.sampleRate <= 768000) {
            const auto rate = static_cast<std::uint32_t>(std::lround(timing.sampleRate));
            const auto found = midiHistories_.find(track.id);
            std::shared_ptr<LiveMidiInput::History> history;
            if (found != midiHistories_.end() && found->second->sampleRate == rate && found->second->filter == filter) {
                history = found->second;
            } else {
                if (lastMidiHistoryId_ == std::numeric_limits<std::int64_t>::max())
                    throw std::overflow_error("MIDI history identifiers exhausted");
                history = std::make_shared<LiveMidiInput::History>(++lastMidiHistoryId_, track.id, rate, filter);
                history->meter = clips.inputMeter(track.id);
            }
            timing.midiHistories.push_back({history, track.layout});
            histories.emplace(track.id, std::move(history));
        }
        const bool monitorMidi = midi && (track.monitorMode == 1 || (track.monitorMode == 2 && armed));
        if (!monitorMidi && !(track.kind == "audio" && armed))
            continue;
        const auto blocked = midi && track.monitorMode == 2 ? clips.monitorRanges(track.id)
                                                           : std::span<const MidiMonitorRange>{};
        const auto& recording = track.recording;
        const auto playGrid = midi && recording.playEnabled && validPlayRate
            ? trackRecordingGridTicks(recording.playGrid) * playQuantizePpq / textproj::kPPQ : 0;
        const auto playForgiveness = playGrid != 0 && std::isfinite(recording.playForgivenessMs)
            ? std::llround(std::clamp(recording.playForgivenessMs, 0., 1000.) * timing.sampleRate / 1000.) : 0;
        Target target{track.id, blocked, filter, playGrid, playForgiveness, track.layout};
        const auto monitorOutput = [&](const auto& outputs) {
            const auto output = outputs.find(track.id);
            if (output == outputs.end()) return false;
            auto& voices = output->second->liveVoices;
            if (!voices) voices = std::make_shared<LiveMidiInput::Voices>();
            LiveMidiInput::Route route;
            route.node = firstMidiEffect(track.id, output->second.get());
            route.voices = voices;
            route.processes = true;
            setTarget(route, target);
            timing.midiInputRoutes.push_back(std::move(route));
            return true;
        };
        if (monitorOutput(timing.midiHardware) || monitorOutput(timing.midiTracks)) continue;
        for (const auto* row : trackDevices(track.id, layout)) {
            auto* node = deviceStage(*row, layout);
            if (!node) continue;
            if (node->eventFlow() == EventFlow::Consume) {
                // Inject once before fan-out, including any earlier MIDI effect.
                if (row->isRack) {
                    if (row->enabled) monitored.emplace(&racks_.at(row->id)->notes, target);
                } else {
                    monitored.emplace(node, target);
                }
                break;
            }
            // Monitor directly unless there is an actual note processor to visit first.
            const auto* deviceNode = dynamic_cast<const device::DeviceNode*>(node);
            if (!target.effect && deviceNode && deviceNode->instance().producesNotes())
                target.effect = node;
        }
    }
    for (const auto& entry : entries_) {
        if (entry.retired || entry.placeholder) {
            midiInputVoices_.erase(entry.hostIndex);
            continue;
        }
        auto& instance = devices_.deviceAt(entry.hostIndex);
        if (instance.eventFlow() != EventFlow::Consume) continue;
        auto& node = devices_.nodeAt(entry.hostIndex);
        const auto target = monitored.find(&node);
        // Keep a disarmed or parked instrument's state until it can render
        // its releases. A retired instance's last graph still owns its state.
        auto voices = midiInputVoices_.find(entry.hostIndex);
        if (target == monitored.end() && voices == midiInputVoices_.end()) continue;
        if (voices == midiInputVoices_.end())
            voices = midiInputVoices_.emplace(entry.hostIndex, std::make_shared<LiveMidiInput::Voices>()).first;
        LiveMidiInput::Route route;
        route.node = inputFor(entry.deviceId, &node, target == monitored.end() ? nullptr : &target->second);
        route.voices = voices->second;
        route.processes = node.eventFlow() == EventFlow::Consume;
        if (target != monitored.end()) setTarget(route, target->second);
        timing.midiInputRoutes.push_back(std::move(route));
    }
    for (auto& [id, rack] : racks_) {
        const auto target = monitored.find(&rack->notes);
        if (target == monitored.end() && !rack->liveVoices) continue;
        if (!rack->liveVoices) rack->liveVoices = std::make_shared<LiveMidiInput::Voices>();
        LiveMidiInput::Route route;
        route.node = inputFor(id, &rack->notes, target == monitored.end() ? nullptr : &target->second);
        route.voices = rack->liveVoices;
        route.processes = true;
        if (target != monitored.end()) setTarget(route, target->second);
        timing.midiInputRoutes.push_back(std::move(route));
    }
    const auto retainOutputs = [&](const auto& outputs) {
        for (const auto& [track, output] : outputs) {
            const auto* voice = output->liveVoices.get();
            if (!voice || std::any_of(timing.midiInputRoutes.begin(), timing.midiInputRoutes.end(),
                                      [voice](const auto& route) { return route.voices.get() == voice; })) continue;
            LiveMidiInput::Route route;
            route.node = firstMidiEffect(track, output.get());
            route.voices = output->liveVoices;
            route.processes = true;
            timing.midiInputRoutes.push_back(std::move(route));
        }
    };
    retainOutputs(timing.midiHardware);
    retainOutputs(timing.midiTracks);
    if (!model.keyTunings.empty() || std::any_of(timing.midiInputRoutes.begin(), timing.midiInputRoutes.end(),
                    [](const auto& route) { return route.processes && route.playGrid != 0; }))
        timing.playQuantizeClock.emplace(timing.tempo, timing.sampleRate);
    midiHistories_.swap(histories);
    prepareMidiPreview(timing, model);
}

void Session::prepareMidiPreview(TimingView& timing, const rows::Model& model) {
    std::map<const Node*, std::int64_t> targets;
    const DeviceLayout layout(model);
    for (const auto& track : model.tracks) {
        if ((track.kind != "midi" && track.kind != "instrument" && track.kind != "audio") ||
            track.frozen || frozenGroupChildren_.contains(track.id))
            continue;
        for (const auto* row : trackDevices(track.id, layout)) {
            auto* node = deviceStage(*row, layout);
            if (!node || node->eventFlow() != EventFlow::Consume) continue;
            if (row->isRack) {
                if (!row->enabled) break;
                const auto path = trackEventPath(track.id, layout);
                auto& instruments = timing.rackInstruments[track.id];
                for (const auto* child : path.first)
                    if (child->eventFlow() == EventFlow::Consume && !rackIds_.contains(child))
                        instruments.push_back(child);
                if (instruments.empty()) break;
                node = &racks_.at(row->id)->notes;
            }
            targets.emplace(node, track.id);
            midiPreviewVoices_.try_emplace(node);
            break;
        }
    }
    timing.midiPreviewRoutes.reserve(midiPreviewVoices_.size());
    for (auto& [node, voice] : midiPreviewVoices_) {
        const auto target = targets.find(node);
        timing.midiPreviewRoutes.push_back({node, &voice, target == targets.end() ? 0 : target->second});
    }
}

const device::DeviceInstance* Session::resolvedAutomationDevice(
    std::int64_t id, const rows::Model& model, bool requireAudioEffect) const noexcept {
    const auto* entry = entryFor(id);
    if (!entry || entry->retired || entry->parked || entry->placeholder)
        return nullptr;

    // A preview can propose different rows with the same numeric device ID.
    const auto row = std::find_if(model.devices.begin(), model.devices.end(),
        [id](const auto& candidate) { return candidate.id == id; });
    if (row == model.devices.end() || !row->pluginRefId || row->pluginRefId != entry->resolvedPluginRef)
        return nullptr;
    const auto reference = std::find_if(model.pluginRefs.begin(), model.pluginRefs.end(),
        [&](const auto& candidate) { return candidate.id == *row->pluginRefId; });
    if (reference == model.pluginRefs.end() || reference->format != entry->resolvedFormat ||
        reference->uid != entry->resolvedUid)
        return nullptr;

    const auto& instance = devices_.deviceAt(entry->hostIndex);
    if (!instance.loaded())
        return nullptr;
    // Switching a note processor off also needs a protocol to release notes
    // it holds or generated. Until that exists, only audio effects can play
    // an Activator lane.
    if (requireAudioEffect && (reference->subtype != "effect" || instance.eventFlow() != EventFlow::Through))
        return nullptr;
    return &instance;
}

std::shared_ptr<DeviceAutomationBinding> Session::bindResolvedDeviceAutomation(
    std::shared_ptr<const AutomationProgram> program, const std::set<std::int64_t>& suspended,
    const rows::Model& model) {
    return bindDeviceAutomation(std::move(program), suspended, transport_, spec_.sampleRate,
        [&](std::int64_t id, std::uint32_t parameter) -> std::optional<DeviceParameterSteps> {
            const auto* instance = resolvedAutomationDevice(id, model);
            if (!instance) return DeviceParameterSteps{};
            const auto native = entryFor(id)->resolvedFormat == "clap" ? device::ClapDevice::paramIdToText(parameter)
                                                                     : std::to_string(parameter);
            const auto* descriptor = instance->findParam(native);
            if (!descriptor) return DeviceParameterSteps{};
            if (!descriptor->automatable) return std::nullopt;
            if (descriptor->missing) return DeviceParameterSteps{};
            if (descriptor->shape == device::ParamShape::Switch)
                return DeviceParameterSteps{true, 2};
            if (parameter == 1 && instance->identity().format == "internal" &&
                instance->identity().uid == "org.adidaw.builtin.auto-filter")
                return DeviceParameterSteps{true, 10, 11};
            const bool stepped = descriptor->shape == device::ParamShape::Menu || descriptor->stepCount > 1;
            return DeviceParameterSteps{stepped, descriptor->stepCount};
        }, [&](std::int64_t id) {
            const auto* entry = entryFor(id);
            if (entry && entry->placeholder && !entry->retired && !entry->parked)
                return DeviceActivatorTarget::WaitingForPlugin;
            return resolvedAutomationDevice(id, model, true) ? DeviceActivatorTarget::Available
                                                              : DeviceActivatorTarget::Unsupported;
        });
}

const char* Session::primeExternalSources(ClipPlayback& clips, const TimingView& timing,
                                          std::int64_t tick, bool followDriver,
                                          std::optional<DriverClock>& origin,
                                          std::chrono::milliseconds budget,
                                          const std::function<bool()>& guard) const {
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + budget;
    const char* invalidated = nullptr;
    const auto sameTransport = [&](const DriverClock& clock) {
        if (!origin) origin = clock;
        if (clock.revision == origin->revision && clock.playing == origin->playing) return true;
        invalidated = "the driver transport changed while preparing external tempo source pages";
        return false;
    };
    const std::function<bool()> stillCurrent = [&] {
        if (!guard()) {
            invalidated = "external tempo preparation became stale before its source pages were ready";
            return false;
        }
        DriverClock clock;
        return !readDriverClock(clock) || sameTransport(clock);
    };
    const auto waitForClock = [&](DriverClock& clock) {
        while (!readDriverClock(clock)) {
            if (std::chrono::steady_clock::now() >= deadline || !stillCurrent()) return false;
            std::this_thread::sleep_for(1ms);
        }
        return sameTransport(clock);
    };
    const auto prime = [&](const Transport& requested, std::chrono::milliseconds timeout) {
        if (!requested.looping()) return clips.primeAt(requested, timeout, true, stillCurrent);
        Transport loopHead = requested;
        loopHead.locate(timing.loopBegin);
        // Keep one request for both positions until the worker completes it.
        return clips.primeAt(requested, loopHead, timeout, true, stillCurrent);
    };
    const auto position = [&](const DriverClock& clock) {
        return clock.playing && followDriver ? clock.sample : timing.sampleForTick(tick);
    };
    do {
        DriverClock before;
        if (!stillCurrent() || !waitForClock(before)) break;
        const auto at = position(before);
        Transport requested;
        requested.locate(at);
        if (timing.settings.hasLoop && !before.selectionPlayback)
            requested.loop(timing.loopBegin, timing.loopEnd, timing.settings.loopEnabled);
        requested.play();
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (!prime(requested, std::max(remaining, 0ms))) break;
        DriverClock after;
        if (!waitForClock(after)) break;
        const auto current = position(after);
        requested.locate(current);
        if (current == at || prime(requested, 0ms)) return nullptr;
    } while (!invalidated && std::chrono::steady_clock::now() < deadline);
    if (invalidated) return invalidated;
    if (clips.readErrors() != 0) return "a source read failed while preparing external tempo source pages";
    return "external tempo source pages are not ready at the current driver position";
}

std::shared_ptr<ClipPlayback> Session::pollExternalSources(const std::shared_ptr<const TimingView>& timing) {
    using namespace std::chrono_literals;
    auto& worker = *liveTempoPrime_;
    if (!worker.current) {
        auto work = std::make_shared<LiveTempoPrime::Work>();
        work->serial = polledTempoSerial_;
        work->rebuilds = stats_.rebuilds;
        work->source = appliedSource_;
        work->sequence = appliedSource_.sequence();
        work->tick = *primeExternalAt_;
        work->bpm = timing->spec.externalTempoBpm;
        work->reset = !primeExternalFollowDriver_;
        DriverClock clock;
        if (readDriverClock(clock)) work->origin = clock;
        std::vector<std::int64_t> monitored;
        // The same tracks prepareInputMonitors will serve on this candidate.
        if (timing->spec.performanceState && !timing->spec.exporting) {
            for (const auto& track : model_.tracks) {
                if (inputMonitorEligible(track) && track.monitorMode == 1)
                    monitored.push_back(track.id);
            }
        }
        work->run = [this, project = clipProject_, timing, monitored = std::move(monitored),
                     sourceCurrent = *externalSourceGuard_,
                     tick = *primeExternalAt_, follow = primeExternalFollowDriver_]
                    (LiveTempoPrime::Work& job, std::stop_token stop) {
            const auto current = [&] {
                return !stop.stop_requested() && !job.cancelled.load(std::memory_order_acquire) && sourceCurrent();
            };
            if (!current()) {
                job.error = "external tempo packet expired or was superseded before priming";
                return;
            }
            if (!job.clips) {
                const auto& format = timing->spec;
                job.clips = std::make_shared<ClipPlayback>(project, transport_, format.sampleRate,
                    format.channels, format.maxFrames, format.progressiveDecoder, false,
                    ClipPlayback::WarpPlayback::Streaming, true);
                for (const auto track : monitored) job.clips->useMonitoredInput(track);
            }
            if (const auto* failure = primeExternalSources(*job.clips, *timing, tick, follow,
                    job.origin, 60s, current)) job.error = failure;
        };
        worker.current = std::move(work);
        worker.submit();
        return {};
    }

    auto& work = *worker.current;
    // The worker checked the current playhead before returning. There can be
    // another callback before the owner collects it. Check without waiting;
    // if it moved out of the ready window, let the same worker catch up.
    const auto current = [&] { return (*externalPublishGuard_)(); };
    if (primeExternalSources(*work.clips, *timing, *primeExternalAt_, primeExternalFollowDriver_,
            work.origin, 0ms, current)) {
        if (current()) worker.submit();
        return {};
    }
    return work.clips;
}

bool Session::rebuild() {
    if(const auto preview=rebuildGestureRuntime(gestureRuntime_))return *preview;
    error_.clear();
    if (!loaded_) {
        error_ = "no project loaded";
        return false;
    }
    (void)mainLoudness_.prepare(spec_.sampleRate,spec_.channels);
    auto timing = std::make_shared<TimingView>();
    timing->session=this;
    timing->gestureAudio=gestureAudio_;
    timing->gestureGeneration=gestureAudio_->reserveGeneration();
    const auto gestureGeneration=timing->gestureGeneration;
    timing->sampleRate = spec_.sampleRate;
    timing->spec = spec_;
    timing->settings=spec_.performanceState ? transportSettings_ : TransportSettings{};
    timing->inputSlice.resize(64);
    timing->outputSlice.resize(static_cast<std::size_t>(std::max(64, spec_.channels)));
    timing->outputSlice64.resize(timing->outputSlice.size());
    timing->tempo = TempoMap::fromRows(playbackModel_.tempo);
    if (preparingClockReturn_) {
        const auto tick = *preparingClockReturn_;
        timing->clockReturn = TimingView::ClockReturn{timing->sampleForTick(tick), tick};
    }
    timing->hasSceneTempo = sceneTempoActive_ || (sceneClockPending() && preparedScene_->tempoBpm > 0);
    timing->scales = scales_;
    const auto loopSample = [&](std::int64_t ticks) { return timing->sampleForTick(ticks); };
    timing->setBraceSamples(loopSample(transportSettings_.loopStartTicks), loopSample(transportSettings_.loopEndTicks));
    // Snapshot has tempo but no meter data. rows::readModel reads this vector
    // from time_signature_map, sorted by position and id.
    timing->signatures = playbackSignatures(model_);
    timing->prepareDeviceClockChanges();
    auto suspended = overridden_;
    suspended.insert(writingAutomation_.begin(), writingAutomation_.end());
    // Prime and launch preparation consult clipProject_ before the candidate
    // graph exists. Early exits must leave the last projection in place.
    struct Projection {
        std::shared_ptr<const ClipProject>& active;
        std::shared_ptr<const ClipProject> previous;
        bool published = false;
        ~Projection() { if (!published) active = std::move(previous); }
    } projection{clipProject_, clipProject_};
    std::shared_ptr<ClipPlayback> nextClips;
    try {
        clipProject_ = reprojectClipGrooves(clipProject_, playbackModel_, spec_.sampleRate, suspended);
        if (polledTempoSerial_ != 0) {
            nextClips = pollExternalSources(timing);
            if (!nextClips) return false;
        } else {
            nextClips = std::make_shared<ClipPlayback>(clipProject_, transport_, spec_.sampleRate,
                spec_.channels, spec_.maxFrames, spec_.progressiveDecoder, spec_.synchronousClipReads,
                ClipPlayback::WarpPlayback::Streaming, true); // Auto Fades in playback and every render
        }
        prepareLaunchAudio(*timing, model_, *nextClips);
        prepareInputMonitors(*timing, model_, *nextClips);
    } catch (const std::exception& e) { error_ = e.what(); return false; }
    // ADR-0164: the automation this graph plays, bound to strips, less every
    // lane the user overrode. An override of a lane that is gone goes with it.
    const std::shared_ptr<const AutomationProgram> program =
        compileAutomation(playbackModel_, spec_.sampleRate);
    if (polledTempoSerial_ == 0) {
        if (primeExternalAt_) {
            using namespace std::chrono_literals;
            std::optional<DriverClock> origin;
            // The caller's guard is consulted once, below, after the owner has
            // looked at the sources this candidate replaces, as it was before
            // DF-E117. A guard may observe a slot that the driver starts during
            // preparation, and that slot must start after the owner's own check.
            // So this wait never consults it, however long the pages take.
            if (const auto* failure = primeExternalSources(*nextClips, *timing, *primeExternalAt_,
                    primeExternalFollowDriver_, origin, 800ms, [] { return true; })) {
                error_ = failure;
                return false;
            }
        } else {
            primeWhilePlaying(nextClips, *timing);
        }
    }
    timing->protectExternalSessionAudio = primeExternalAt_.has_value() && !timing->preparedScene;
    if (timing->protectExternalSessionAudio) {
        const auto* prior = dynamic_cast<const TimingView*>(graph_.currentTransportState());
        if (prior && prior->launchAudio) {
            DriverClock clock;
            std::array<LaunchTrackStatus,kMaximumStoredLaunchTracks> tracks{};
            LaunchStatusHeader status;
            if (readDriverClock(clock) && clock.playing && readLaunchStatus(tracks,status) &&
                status.transportPlaying && status.incarnation == prior->launchAudio->incarnation()) {
                for (const auto& track : std::span(tracks).first(status.trackCount)) {
                    const auto dropsWarp = prior->launchAudio->dropsWorkerWarp(timing->launchAudio.get(),clock.sample,
                                                                             track.track,track.clip);
                    if (!dropsWarp && !prior->launchAudio->dropsPinnedPages(timing->launchAudio.get(),clock.sample,
                                                                          track.track,track.clip)) continue;
                    error_ = "Session clips#" + std::to_string(track.clip) + (dropsWarp
                        ? ": external tempo has no source for the running worker-stretched slot"
                        : ": external tempo needs the active unwarped page bank");
                    return false;
                }
            }
        }
    }
    if (externalPublishGuard_ && *externalPublishGuard_ && !(*externalPublishGuard_)()) {
        error_ = "external tempo preparation became stale";
        return false;
    }
    prepareSourceReadiness(*timing, *nextClips);
    // DeviceHost can request another graph independently of this call. Keep
    // its old sources alive until the new reader and clock are published.
    auto previousBindings = devices_.rebuildSpec();
    auto previousClips = clips_;
    auto previousMidi = midi_;
    auto previousStripAutomation = stripAutomation_;
    auto previousDeviceAutomation = deviceAutomation_;
    auto previousOverridden = overridden_;
    auto previousWriting = writingAutomation_;
    auto previousHistories = midiHistories_;
    auto previousVoices = midiInputVoices_;
    std::set<const Node*> previousPreviews;
    for (const auto& entry : midiPreviewVoices_) previousPreviews.insert(entry.first);
    std::vector<RackNodes*> unvoicedRacks;
    for (const auto& entry : racks_)
        if (!entry.second->liveVoices) unvoicedRacks.push_back(entry.second.get());
    std::map<std::int64_t, double> previousGains;
    for (const auto& [id, gain] : inputGains_)
        if (gain) previousGains.emplace(id, gain->targetGain());

    const char* sourceFailure = nullptr;
    std::size_t retainedSceneBanks = 0;
    bool ok = false;
    bool rebinding = false;
    bool attached = false;
    try {
        clips_ = std::move(nextClips);
        stripAutomation_ = bindStripAutomation(program, suspended);
        deviceAutomation_ = bindResolvedDeviceAutomation(program, suspended, model_);
        const auto grooveLane = clipProject_ ? clipGrooveAmountLane(*clipProject_) : std::nullopt;
        for (auto it = overridden_.begin(); it != overridden_.end();) {
            bool known = grooveLane && *grooveLane == *it;
            for (const auto& [key, laneId] : stripAutomation_->laneFor) known = known || laneId == *it;
            for (const auto& [key, laneId] : stripAutomation_->sendLaneFor) known = known || laneId == *it;
            for (const auto& [key, laneId] : deviceAutomation_->laneFor) known = known || laneId == *it;
            it = known ? std::next(it) : overridden_.erase(it);
        }
        for (auto it = writingAutomation_.begin(); it != writingAutomation_.end();) {
            bool known = grooveLane && *grooveLane == *it;
            for (const auto& [key, laneId] : stripAutomation_->laneFor) known = known || laneId == *it;
            for (const auto& [key, laneId] : stripAutomation_->sendLaneFor) known = known || laneId == *it;
            for (const auto& [key, laneId] : deviceAutomation_->laneFor) known = known || laneId == *it;
            it = known ? std::next(it) : writingAutomation_.erase(it);
        }
        for (const auto& track : model_.tracks) {
            double db = 0.0;
            for (const auto& strip : model_.strips)
                if (strip.trackId == track.id) db = strip.inputGainDb;
            if (db != 0.0 || inputGains_.contains(track.id)) {
                auto& gain = inputGains_[track.id];
                if (!gain) gain = std::make_unique<InputGainNode>();
                gain->setDb(db);
            }
        }
        rebinding = true;
        strips_.setFormat(spec_.channels, spec_.maxFrames);    // a return's loop, for the graph built here
        bindOwnerNodes();                                      // before the graph names them
        auto laneBindings = strips_.captureLanes();
        cueMonitor_.captureLanes(*laneBindings);
        timing->stripLanes = std::move(laneBindings);
        timing->generationControls=nativeGestureControls(*this);
        const auto* previousTiming =
            dynamic_cast<const TimingView*>(devices_.rebuildSpec().transportState.get());
        prepareMidiHardware(*timing, model_, previousTiming);
        const auto eventPath = eventPathFor(model_, *timing);
        auto nextMidi = std::make_shared<MidiClips>(playbackModel_, transport_, spec_.sampleRate, midiState_,
                                              eventPath, clipNoteExpressions(*clipProject_),
                                              spec_.performanceState && !spec_.exporting, &clipGrooves(*clipProject_), clipGrooveAmount(*clipProject_));
        if (timing->launchAudio) nextMidi->attachLaunchPlayback(timing->launchAudio);
        midi_ = std::move(nextMidi);
        prepareMidiInput(*timing, model_, *midi_);
        retainedSceneBanks = timing->launchAudio && sceneTempoBanks_ && !sceneTempoBanks_->periods.empty()
            ? timing->launchAudio->tempoBankCount() : 0;
        const auto* preparedTiming = timing.get();
        attach(std::move(timing)); // publish the matching clock with this graph
        attached = true;
        gestureAudio_->stageReset(gestureGeneration); // tagged, inert until this graph is adopted
        ++stats_.rebuilds;
        const auto canPublish = [&] {
            auto& work = *liveTempoPrime_->current;
            // Preparing the graph can take longer than the original page window.
            // Verify the current playhead again immediately before publication.
            sourceFailure = primeExternalSources(*clips_, *preparedTiming, *primeExternalAt_,
                primeExternalFollowDriver_, work.origin, std::chrono::milliseconds(0), *externalPublishGuard_);
            return !sourceFailure && (*externalPublishGuard_)();
        };
        ok = polledTempoSerial_ != 0 ? devices_.rebuildNow(canPublish) : devices_.rebuildNow();
        if (!ok) error_ = sourceFailure ? sourceFailure : devices_.lastRebuildError();
    } catch (const std::exception& e) {
        error_ = e.what();
    }
    if (!ok) {
        clips_ = std::move(previousClips);
        midi_ = std::move(previousMidi);
        stripAutomation_ = std::move(previousStripAutomation);
        deviceAutomation_ = std::move(previousDeviceAutomation);
        overridden_.swap(previousOverridden);
        writingAutomation_.swap(previousWriting);
        midiHistories_.swap(previousHistories);
        midiInputVoices_.swap(previousVoices);
        // Published preview routes hold raw pointers to map values. Remove
        // only candidate entries, preserving the addresses of active voices.
        std::erase_if(midiPreviewVoices_, [&](const auto& entry) {
            return !previousPreviews.contains(entry.first);
        });
        for (auto* rack : unvoicedRacks) rack->liveVoices.reset();
        std::erase_if(inputGains_, [&](const auto& entry) {
            const auto found = previousGains.find(entry.first);
            if (found == previousGains.end()) return true;
            entry.second->setTargetGain(found->second);
            return false;
        });
        strips_.setFormat(previousBindings.channels, previousBindings.maxFrames);
        if (attached) devices_.attachHost(graph_, std::move(previousBindings));
        if (rebinding) bindOwnerNodes();
        if (sourceFailure && (*externalPublishGuard_)()) {
            liveTempoPrime_->current->rebuilds = stats_.rebuilds;
            liveTempoPrime_->submit();
        }
        return false;
    }
    projection.published = true;
    live_ = true; // durable audio publication; later auxiliary work cannot undo it
    if (driverFormatMatchesSpec_)
        formatPlayable_ = true;
    if (sceneTempoBanks_ && !sceneTempoBanks_->periods.empty()) {
        if (retainedSceneBanks) {
            auto& periods = sceneTempoBanks_->periods;
            if (retainedSceneBanks < periods.size())
                periods.erase(periods.begin(),periods.end()-static_cast<std::ptrdiff_t>(retainedSceneBanks));
            storedLaunchProject_.reset();
            storedLaunchSource_.reset();
        } else {
            sceneTempoBanks_.reset();
        }
    }
    publishedSceneGeneration_.store(gestureGeneration, std::memory_order_release);
    gestureAudio_->publishedGeneration(gestureGeneration);
    syncGraphPresentation();
    return true;
}

void Session::syncGraphPresentation() {
    // The graph may already be audible. Retry on the owner tick if the
    // presentation fails or the audio callback adopts a plan mid-refresh.
    const Graph* current = graph_.currentGraph();
    const auto sequence = current ? current->appliedLatencySequence() : 0;
    presentationPending_ = true;
    try {
        if ((sequence & 1u) != 0) {
            refreshProblems();
            return;
        }
        const bool published = cueMonitor_.publish(cueSettings_, spec_.sampleRate, spec_.maxFrames,
                                                   spec_.channels, spec_.performanceState, current);
        attachTaps();
        refreshProblems();
        std::atomic_thread_fence(std::memory_order_acquire);
        if (!published || (current && current->appliedLatencySequence() != sequence)) return;
        presentedGeneration_ = graph_.currentGeneration();
        presentedLatencySequence_ = sequence;
        presentationPending_ = false;
    } catch (const std::exception&) { /* retry on tick */ }
}

void Session::refreshProblems() {
    problems_ = collectProblems(true);
}

std::vector<std::string> Session::exportBlockingProblems() {
    auto problems = collectProblems(false);
    // A range of leading silence can finish without rendering a graph block.
    if (auto remote = offlineRemoteIssue(); !remote.empty())
        problems.push_back(std::move(remote));
    return problems;
}

std::vector<std::string> Session::collectProblems(bool includeUnavailable) {
    auto problems = model_.problems;
    const auto append = [&](const auto& found) {
        problems.insert(problems.end(), found.begin(), found.end());
    };
    if (midi_) append(midi_->problems());
    if (auto* c = clips()) {
        if (includeUnavailable) c->appendPlaybackProblems(problems);
        else c->appendExportBlockingProblems(problems);
    }
    append(sessionProblems_);
    // SC-689: an export leaves out an unsupported rack, as playback does; the Export page names it first.
    if (deviceLayout_ && includeUnavailable) {
        for (const auto& row : model_.devices) {
            if (row.isRack && deviceLayout_->unsupportedRack(row.id) == &row)
                problems.push_back(deviceRef(row) + ": unsupported rack kind " + *row.rackKind +
                                   ", rack and children skipped");
        }
    }
    if (includeUnavailable) {
        append(launchProblems_);
        for (const auto& row : model_.devices) {
            const auto* entry = entryFor(row.id);
            if (entry && entry->placeholder && !entry->retired)
                problems.push_back(deviceRef(row) + ": kept as a placeholder (ADR-0011): " + entry->error);
        }
    }
    append(strips_.problems());
    append(summing_.problems());
    // The program's own findings only when there is automation to find them in:
    // a project with a tempo ramp and no lanes has no automation problem.
    if (stripAutomation_ && stripAutomation_->program && !model_.automationLanes.empty()) {
        append(stripAutomation_->program->problems());
        append(stripAutomation_->problems);
    }
    if (deviceAutomation_) {
        append(deviceAutomation_->problems);
        if (includeUnavailable) append(deviceAutomation_->waitingForPlugins);
    }
    append(deviceSourceProblems_);
    if (includeUnavailable) append(placeholderAutomationProblems_);
    append(graph_.problems());
    if (!devices_.lastRebuildError().empty())
        problems.push_back("graph rebuild failed: " + devices_.lastRebuildError());
    return problems;
}

bool Session::parkedDevice(const rows::Device &device) const {
    const auto track = deviceLayout_->trackOf(device.id);
    return track && (frozenSources_.contains(*track) || frozenGroupChildren_.contains(*track));
}
namespace {
TempoRampSpan tempoSpan(const rows::TempoEvent& left, const rows::TempoEvent& right) {
    return left.rampSpan.value_or(TempoRampSpan{left.posTicks, right.posTicks, left.bpm, right.bpm});
}

void appendAuthoredTempo(std::vector<rows::TempoEvent>& result,
                         const std::vector<rows::TempoEvent>& authored, std::int64_t boundary) {
    const auto next = std::upper_bound(authored.begin(), authored.end(), boundary,
        [](auto tick, const auto& event) { return tick < event.posTicks; });
    rows::TempoEvent resume{boundary, TempoMap::fromRows(authored).bpmAt(boundary), 0, 0};
    if (next != authored.begin() && next != authored.end()) {
        const auto& previous = *std::prev(next);
        resume.curve = previous.curve;
        resume.tension = previous.tension;
        if (resume.curve != 0 && previous.posTicks != boundary) resume.rampSpan = tempoSpan(previous, *next);
    }
    result.push_back(resume);
    result.insert(result.end(), next, authored.end());
}
}  // namespace

std::vector<rows::TempoEvent> Session::playbackTempo(const rows::Model& model) const {
    if (performedTempo_.empty()) {
        if (spec_.externalTempoBpm) return {rows::TempoEvent{0, *spec_.externalTempoBpm, 0, 0}};
        return model.tempo;
    }
    auto result = performedTempo_;
    if (authoredResumeAt_) {
        const auto boundary = *authoredResumeAt_;
        std::erase_if(result, [boundary](const auto& event) { return event.posTicks >= boundary; });
        appendAuthoredTempo(result, model.tempo, boundary);
        if (result.size() > 4096)
            throw std::runtime_error("performed tempo history exceeds 4096 boundaries");
    }
    return result;
}

const std::vector<rows::TimeSignature>& Session::playbackSignatures(const rows::Model& model) const noexcept {
    return performedSignatures_.empty() ? model.signatures : performedSignatures_;
}
bool Session::readPlayback(const Store &store) {
    try {
        auto& db = const_cast<SQLite::Database&>(store.db());
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(db.getHandle()) != 0)
            read.emplace(db, SQLite::TransactionBehavior::DEFERRED);
        if (auto problem = store.essentialExtensionProblem(kPlaybackSchemaUserVersion); !problem.empty())
            throw std::runtime_error(problem);
        auto nextModel = rows::readModel(store);
        // Unrelated edits retain active scene banks. After hand-back the
        // elapsed map is only needed for this uninterrupted stretch of playback.
        const bool authoredClockChanged =
            !std::ranges::equal(model_.tempo, nextModel.tempo, [](const auto& a, const auto& b) {
                return a.posTicks == b.posTicks && a.bpm == b.bpm && a.curve == b.curve &&
                       a.tension == b.tension && a.rampSpan == b.rampSpan;
            }) || !std::ranges::equal(model_.signatures, nextModel.signatures, [](const auto& a, const auto& b) {
                return a.posTicks == b.posTicks && a.numerator == b.numerator && a.denominator == b.denominator;
            });
        const bool stoppedPending = sceneClockPending() && launchAudioDriver_ &&
            launchAudioDriver_->stoppedPreparedSceneToken() >= preparedScene_->token &&
            !playbackRunning_.load(std::memory_order_acquire);
        const bool retireSceneClock = !externalPublishGuard_ &&
            ((hasPerformedSceneClock() && (!playbackRunning_.load(std::memory_order_acquire) ||
                                            authoredClockChanged || returnedClockDiscontinuous())) ||
             (sceneClockPending() && (stoppedPending || authoredClockChanged)));
        std::optional<DeviceLayout> nextLayout;
        nextLayout.emplace(nextModel);
        // A key edit reuses the MIDI devices but publishes a new playback clock.
        std::optional<ScaleTimeline> nextScales;
        if (!nextModel.keyTunings.empty() || std::ranges::any_of(nextModel.pluginRefs, [](const auto& ref) {
                return ref.format == "internal" && ref.subtype == "midi_effect";
            }))
            nextScales = readScaleTimeline(store).timeline;
        auto nextManualArms = readManualTrackArms(db);
        auto nextTransport = readTransportSettings(store);
        auto nextCue = readCueSettings(store);
        // Keep the verified cached sound when clip volume alone changed.
        // Other source changes still fail validation.
        nextModel.staleFrozenTracks = freeze::staleVolumeTracks(const_cast<Store &>(store));
        freeze::remember(const_cast<Store &>(store));
        const auto cached = freeze::renders(const_cast<SQLite::Database &>(store.db()));
        const bool keepExternalOnRetire = retireSceneClock && sceneClockPending() &&
            sceneClockRollback_ && !sceneClockRollback_->sceneTempo;
        const bool clearSceneTempo = retireSceneClock && sceneTempoActive_;
        const bool nextHasExternalTempo = clearSceneTempo
            ? (keepExternalOnRetire && (sceneClockRollback_->externalBpm || !sceneClockRollback_->tempo.empty()))
            : (spec_.externalTempoBpm || !performedTempo_.empty());
        if (nextHasExternalTempo && !cached.empty())
            throw std::runtime_error("unfreeze cached tracks before preparing an external tempo generation");
        std::set<std::int64_t> before, after;
        for (const auto &entry : frozenSources_)
            before.insert(entry.first);
        for (const auto &row : cached)
            after.insert(adi::detail::signedInteger(row.at("track_id")));
        if (loaded_ && playbackRunning_.load(std::memory_order_acquire) && before != after)
            throw std::runtime_error("stop playback before freezing or unfreezing");
        auto nextPlayback = nextModel;
        if (!clearSceneTempo) {
            nextPlayback.tempo = playbackTempo(nextModel);
        } else if (keepExternalOnRetire) {
            if (!sceneClockRollback_->tempo.empty()) {
                nextPlayback.tempo = sceneClockRollback_->tempo;
                if (sceneClockRollback_->authoredResume) {
                    const auto boundary = *sceneClockRollback_->authoredResume;
                    std::erase_if(nextPlayback.tempo, [boundary](const auto& event) { return event.posTicks >= boundary; });
                    appendAuthoredTempo(nextPlayback.tempo, nextModel.tempo, boundary);
                }
            } else if (sceneClockRollback_->externalBpm) {
                nextPlayback.tempo = {rows::TempoEvent{0, *sceneClockRollback_->externalBpm, 0, 0}};
            } else {
                nextPlayback.tempo = nextModel.tempo;
            }
        } else {
            nextPlayback.tempo = nextModel.tempo;
        }
        std::map<std::int64_t, std::pair<std::int64_t, std::int64_t>> nextFrozenSources;
        std::set<std::int64_t> nextFrozenGroupChildren;
        auto nextVerified = verifiedFrozenMedia_;
        for (const auto &[root, members] : freeze::groups(const_cast<SQLite::Database &>(store.db()))) {
            (void)root;
            for (const auto &member : members)
                nextFrozenGroupChildren.insert(member.id);
        }
        std::erase_if(nextPlayback.clips,
                      [&](const auto &clip) { return nextFrozenGroupChildren.contains(clip.trackId); });
        std::int64_t ordinal = 0;
        std::set<std::int64_t> used;
        for (const auto &clip : nextModel.clips)
            used.insert(clip.id);
        for (const auto &track : nextModel.tracks)
            used.insert(track.id);
        auto synthetic = [&] {
            while (used.contains(-1 - ordinal))
                ++ordinal;
            const auto id = -1 - ordinal++;
            used.insert(id);
            return id;
        };
        for (const auto &render : cached) {
            const auto id = adi::detail::signedInteger(render.at("track_id"));
            for (const auto *field : {"pre_media_id", "post_media_id"}) {
                const auto mediaId = adi::detail::signedInteger(render.at(field));
                SQLite::Statement q(
                    store.db(),
                    "SELECT hash_blake3,rel_path,abs_path_hint,orig_name FROM media_files WHERE id=?");
                q.bind(1, mediaId);
                if (!q.executeStep())
                    throw std::runtime_error("freeze cache media is missing");
                Payload row = {
                    {"orig_name", q.getColumn(3).getString()},
                    {"hash_blake3", q.getColumn(0).getString()},
                    {"rel_path", q.getColumn(1).isNull() ? Payload() : Payload(q.getColumn(1).getString())},
                    {"abs_path_hint",
                     q.getColumn(2).isNull() ? Payload() : Payload(q.getColumn(2).getString())}};
                const auto key = row.dump();
                auto &verified = nextVerified[mediaId];
                std::error_code statusError;
                const auto size = std::filesystem::file_size(verified.file, statusError);
                bool current = !statusError && verified.row == key && verified.size == size;
                const auto modified = std::filesystem::last_write_time(verified.file, statusError);
                current = current && !statusError && modified == verified.modified;
                if (!current) {
                    std::string error;
                    const auto resolved = media::resolveMedia(media::projectFolder(store), row, error);
                    if (resolved.empty())
                        throw std::runtime_error("freeze cache media: " + error);
                    verified = {key, resolved, std::filesystem::file_size(resolved),
                                std::filesystem::last_write_time(resolved)};
                }
                // Use the verified resolution in this private playback model;
                // a missing relative path can have a valid original/collected fallback.
                const auto entry = std::find_if(nextPlayback.media.begin(), nextPlayback.media.end(),
                                                [mediaId](const auto &item) { return item.id == mediaId; });
                if (entry == nextPlayback.media.end())
                    throw std::runtime_error("freeze cache has no playback media row");
                entry->relPath = media::pathUtf8(verified.file);
            }
            const auto dry = synthetic(), wet = synthetic();
            nextFrozenSources.emplace(id, std::pair{dry, wet});
            std::erase_if(nextPlayback.clips, [id](const auto &clip) { return clip.trackId == id; });
            const auto frames = adi::detail::signedInteger(render.at("frames"));
            const auto rate = adi::detail::signedInteger(render.at("sample_rate"));
            if (static_cast<long double>(frames) * 1000000000.0L / static_cast<long double>(rate) >
                static_cast<long double>(std::numeric_limits<std::int64_t>::max()))
                throw std::runtime_error("freeze duration exceeds project clock range");
            for (unsigned point = 0; point < 2; ++point) {
                rows::Clip clip;
                clip.id = point ? wet : dry;
                clip.trackId = clip.id;
                clip.kind = "audio";
                clip.timeBase = 1;
                clip.posNs = 0;
                clip.lengthNs = static_cast<std::int64_t>(
                    std::llround(static_cast<long double>(frames) * 1000000000.0L / static_cast<long double>(rate)));
                nextPlayback.clips.push_back(clip);
                rows::AudioClip audio;
                audio.clipId = clip.id;
                audio.mediaId = adi::detail::signedInteger(render.at(point ? "post_media_id" : "pre_media_id"));
                audio.srcLenFrames = frames;
                audio.warpEnabled = false;
                nextPlayback.audioClips.push_back(audio);
            }
        }
        for (const auto &track : nextModel.tracks)
            if (track.frozen && !nextFrozenSources.contains(track.id))
                throw std::runtime_error("legacy frozen flag has no verified cache; unfreeze first");
        const auto nextParked = [&](const rows::Device &device) {
            const auto track = nextLayout->trackOf(device.id);
            return track && (nextFrozenSources.contains(*track) || nextFrozenGroupChildren.contains(*track));
        };
        std::erase_if(nextPlayback.automationLanes, [&](const auto &lane) {
            if (lane.ownerKind == "device") {
                for (const auto &device : nextModel.devices)
                    if (device.id == lane.ownerId)
                        return nextParked(device);
            }
            return lane.ownerKind == "track" && nextFrozenSources.contains(lane.ownerId) &&
                   lane.paramRef == "input_gain";
        });
        auto nextAuditions = auditionedTakeLanes_;
        std::erase_if(nextAuditions, [&](const auto& selection) {
            return nextFrozenSources.contains(selection.first) || nextFrozenGroupChildren.contains(selection.first) ||
                   std::none_of(nextModel.lanes.begin(), nextModel.lanes.end(), [&](const auto& lane) {
                return lane.trackId == selection.first && lane.id == selection.second &&
                       lane.kind == "take" && !lane.muted;
            });
        });
        nextPlayback.auditionedTakeLanes = nextAuditions;
        auto suspended = overridden_;
        suspended.insert(writingAutomation_.begin(), writingAutomation_.end());
        auto nextClipProject =
            readClipProject(store, nextPlayback, storedLaunchIncarnation_ != 0, spec_.sampleRate, &suspended);
        if (read) read->commit();
        if (retireSceneClock) clearSceneClock();
        model_ = std::move(nextModel);
        deviceLayout_.swap(nextLayout);
        scales_ = std::move(nextScales);
        manualTrackArms_ = std::move(nextManualArms);
        transportSettings_ = std::move(nextTransport);
        cueSettings_ = std::move(nextCue);
        playbackModel_ = std::move(nextPlayback);
        frozenSources_.swap(nextFrozenSources);
        frozenGroupChildren_.swap(nextFrozenGroupChildren);
        verifiedFrozenMedia_.swap(nextVerified);
        auditionedTakeLanes_.swap(nextAuditions);
        clipProject_ = std::move(nextClipProject);
        return true;
    } catch (const std::exception &e) {
        error_ = e.what();
        return false;
    }
}

struct SessionEndpoint::EngineEdits final : AppliedObserver {
    AppliedSubscription subscription;
    std::uint64_t applied = 0;
    std::uint64_t rackApplied = 0;
    std::shared_ptr<const std::vector<std::uint8_t>> image;
    std::shared_ptr<const AppliedBatch> latest;
    std::shared_ptr<const AppliedBatch> rackSwitches;
    void committed(std::shared_ptr<const AppliedBatch> batch) override {
        latest.reset();
        rackSwitches.reset();
        image.reset();
        if (batch->operations().empty()) return;
        if (std::ranges::all_of(batch->operations(), [](const auto& op) {
                return op.dispatchedType == "chain.setMute" || op.dispatchedType == "chain.setSolo" ||
                       op.dispatchedType == "chain.setVolume" || op.dispatchedType == "chain.setPan" ||
                       op.dispatchedType == "chain.restoreMix";
            })) {
            rackSwitches = std::move(batch);
            return;
        }
        for (const auto& op : batch->operations())
            if (op.dispatchedType != "routing.setKeyTap" && op.dispatchedType != "routing.connect" &&
                op.dispatchedType != "routing.disconnect") return;
        latest = std::move(batch);
    }
    void sourceInvalidated(const AppliedSource&, AppliedSourceInvalidation) override {
        latest.reset();
        rackSwitches.reset();
    }
};

void Session::observeEngineEdits() {
    auto edits = std::make_shared<SessionEndpoint::EngineEdits>();
    auto observed = appliedSource_.observe(edits);
    edits->subscription = std::move(observed.subscription);
    endpoint_->engineEdits_ = std::move(edits);
}

struct Session::LaunchAudit final : AppliedObserver {
    std::weak_ptr<const SessionEndpoint> endpoint;
    AppliedSubscription subscription;

    void committed(std::shared_ptr<const AppliedBatch> batch) override {
        const auto session = endpoint.lock();
        if (session && session->get() && session->get()->launchIncarnation() != 0)
            (void)dispatchLaunchOperations(*session->get(), *batch);
    }
    void sourceInvalidated(const AppliedSource&, AppliedSourceInvalidation) override {
        subscription.reset();
    }
};

void Session::observeLaunchAudits(bool readOnly) {
    launchAudit_.reset();
    if (readOnly || !spec_.performanceState || spec_.exporting || spec_.launchAudio)
        return;
    auto audit = std::make_shared<LaunchAudit>();
    audit->endpoint = endpoint_;
    audit->subscription = std::move(appliedSource_.observe(audit).subscription);
    launchAudit_ = std::move(audit);
}

std::optional<bool> Session::refreshDeviceKeys(const Store& store, const std::shared_ptr<const std::vector<std::uint8_t>>& image) {
    const auto& receipts = endpoint_->engineEdits_;
    if (!live_ || !receipts || !receipts->latest ||
        gestureHoldsExternalTempo(gestureRuntime_)) return {};
    const auto& batch = *receipts->latest;
    if (!batch.source().sameConnection(adi::appliedSource(store)) ||
        batch.sequence() != appliedSource_.sequence()) return {};
    if (receipts->applied == batch.sequence() && appliedSequence_ == receipts->applied) {
        if (image && receipts->image && (image == receipts->image || *image == *receipts->image)) return true;
        return {};
    }
    if (batch.sequence() != appliedSequence_ + 1) return {};
    auto next = rows::readModel(store);
    if (!next.problems.empty()) return {};
    const auto isKey = [](const rows::Routing& row) {
        return row.srcKind == "track" && row.dstKind == "device" && row.kind == "sidechain";
    };
    std::set<std::int64_t> recipients;
    for (const auto& op : batch.operations()) {
        const auto id = op.payload.at("id").get<std::int64_t>();
        const auto& routes = op.dispatchedType == "routing.disconnect" ? model_.routing : next.routing;
        const auto route = std::find_if(routes.begin(), routes.end(), [&](const auto& row) {
            return row.id == id && isKey(row);
        });
        if (route == routes.end()) return {};
        recipients.insert(route->dstId);
    }
    const auto needsKey = [&](const auto& routes, std::int64_t id) {
        return std::any_of(routes.begin(), routes.end(), [&](const auto& row) {
            return row.enabled && row.dstId == id && isKey(row);
        });
    };
    struct ChangedIntent {
        device::DeviceInstance* instance;
        bool previous;
    };
    std::vector<ChangedIntent> changedIntents;
    changedIntents.reserve(recipients.size());
    auto playbackRoutes = next.routing;
    std::vector<std::string> previousProblems;
    const auto diagnosticCount = sessionProblems_.size();
    bool stagedRoutes = false;
    const auto rollback = [&] {
        if (stagedRoutes) {
            model_.routing.swap(next.routing);
            playbackModel_.routing.swap(playbackRoutes);
            problems_.swap(previousProblems);
            bindOwnerNodes();
        }
        sessionProblems_.resize(diagnosticCount);
        for (auto change = changedIntents.rbegin(); change != changedIntents.rend(); ++change) {
            try { (void)change->instance->configureSidechain(change->previous); }
            catch (const std::exception&) { /* keep the original preparation error */ }
        }
    };

    bool shapeChanged = false;
    try {
        for (const auto id : recipients) {
            const auto before = needsKey(model_.routing, id);
            const auto after = needsKey(next.routing, id);
            if (before == after) continue;
            const auto* entry = entryFor(id);
            if (!entry || entry->retired || entry->parked || entry->placeholder) continue;
            auto* instance = instanceFor(id);
            if (!instance || !instance->loaded()) continue;
            const auto shape = instance->preparationShapeEpoch();
            const auto width = instance->sidechainInputChannels();
            changedIntents.push_back({instance, before});
            if (!instance->configureSidechain(after)) {
                const auto problem = "devices#" + std::to_string(id) + ": key input is unavailable";
                if (std::find(sessionProblems_.begin(), sessionProblems_.end(), problem) == sessionProblems_.end())
                    sessionProblems_.push_back(problem);
            }
            shapeChanged = shapeChanged || shape != instance->preparationShapeEpoch() ||
                           width != instance->sidechainInputChannels();
        }

        if (shapeChanged) {
            // The adapter cannot activate a dormant bus in a preserved graph.
            // The full path prepares it behind its existing reactivation gate.
            // Keep the authored receipt pending if preparation refuses.
            model_.routing.swap(next.routing);
            playbackModel_.routing.swap(playbackRoutes);
            problems_.swap(previousProblems);
            stagedRoutes = true;
            // As on an ordinary refresh, release a completed preview's
            // reader selection before building a new timing generation.
            if (gestureClips(gestureRuntime_))
                (void)refreshGestureRuntime(gestureRuntime_, store);
            if (!rebuild()) {
                rollback();
                return false;
            }
        } else {
            // Source and tap changes against an already prepared shape keep
            // the current readers, timing view and device DSP running.
            if (!devices_.publishDeviceKeys(next, [this] { return &model_; })) {
                error_ = devices_.lastRebuildError();
                rollback();
                return false;
            }
            model_.routing.swap(next.routing);
            playbackModel_.routing.swap(playbackRoutes);
            ++stats_.rebuilds;
            syncGraphPresentation();
        }
    } catch (const std::exception& failure) {
        rollback();
        error_ = failure.what();
        return false;
    }

    if (!sidechainListen_.empty()) {
        std::set<std::int64_t> activeKeyed;
        for (const auto& route : model_.routing)
            if (route.enabled && route.kind == "sidechain" && route.dstKind == "device")
                activeKeyed.insert(route.dstId);
        std::erase_if(sidechainListen_, [&](std::int64_t id) {
            if (activeKeyed.contains(id)) return false;
            if (auto* node = nodeFor(id)) node->setSidechainListen(false);
            return true;
        });
    }
    appliedSequence_ = receipts->applied = batch.sequence();
    receipts->image = image;
    error_.clear();
    return true;
}

bool Session::refreshRackControls(const Store& store) {
    const auto& edits = endpoint_->engineEdits_;
    if (!live_ || rackControlBasis_.empty() || !edits || !edits->rackSwitches || externalPublishGuard_ ||
        isGestureCommittedRefresh(gestureRuntime_) ||
        !appliedSource_.sameConnection(adi::appliedSource(store)))
        return false;
    const auto& batch = *edits->rackSwitches;
    if (batch.sequence() != appliedSource_.sequence()) return false;
    const bool repeat = batch.sequence() == appliedSequence_ && batch.sequence() == edits->rackApplied;
    if (!repeat && batch.sequence() != appliedSequence_ + 1) return false;
    // Collect and other file operations can change material without a new
    // journal sequence. Reuse the graph only for the same typed project image.
    if (readTransportSettings(store) != transportSettings_ || readCueSettings(store) != cueSettings_ ||
        captureRackControlBasis(store) != rackControlBasis_) return false;
    const auto next = rows::readModel(store);
    if (!next.problems.empty() || next.deviceChains.size() != model_.deviceChains.size() ||
        next.deviceChains.size() != playbackModel_.deviceChains.size()) return false;
    for (std::size_t i = 0; i < next.deviceChains.size(); ++i) {
        const auto& row = next.deviceChains[i];
        const auto& current = model_.deviceChains[i];
        if (row.id != current.id || row.parentDeviceId != current.parentDeviceId || row.trackId != current.trackId ||
            row.id != playbackModel_.deviceChains[i].id) return false;
        if (repeat && (row.muted != current.muted || row.soloed != current.soloed ||
                       row.volumeDb != current.volumeDb || row.pan != current.pan)) return false;
    }
    if (repeat) return true;
    auto nextControls = rackControls(next);
    gestureAudio_->publishRackControls(std::move(nextControls));
    // The committed receipt contains only chain mixer controls. Keep the
    // indexed rows at their stable addresses and update both model views.
    for (std::size_t i = 0; i < next.deviceChains.size(); ++i) {
        const auto& row = next.deviceChains[i];
        model_.deviceChains[i].muted = playbackModel_.deviceChains[i].muted = row.muted;
        model_.deviceChains[i].soloed = playbackModel_.deviceChains[i].soloed = row.soloed;
        model_.deviceChains[i].volumeDb = playbackModel_.deviceChains[i].volumeDb = row.volumeDb;
        model_.deviceChains[i].pan = playbackModel_.deviceChains[i].pan = row.pan;
    }
    appliedSequence_ = edits->rackApplied = batch.sequence();
    return true;
}

bool Session::load(const Store& store, DeviceLoader loader, SessionSpec spec) {
    if (!prepareLoad(store, std::move(loader), spec, LoadMode::synchronous)) return false;
    while (pendingLoad_->next < pendingLoad_->deviceRows.size())
        if (!loadNextDevice(store)) return false;
    return finishLoad(store);
}

bool Session::beginLoad(const Store& store, DeviceLoader loader, SessionSpec spec) {
    return prepareLoad(store, std::move(loader), spec, LoadMode::current);
}

bool Session::beginLoadFromSnapshot(const Store& store, DeviceLoader loader, SessionSpec spec) {
    return prepareLoad(store, std::move(loader), spec, LoadMode::borrowedSnapshot);
}

bool Session::prepareLoad(const Store& store, DeviceLoader loader, SessionSpec spec, LoadMode mode) {
    if(audio::onAudioThread)return false;
    error_.clear();
    if (loaded_ || pendingLoad_) {
        // One session, one project. A second project is a second session --
        // the instances this one holds are in a graph that may be rendering.
        error_ = "a project is already loaded in this session";
        return false;
    }
    launchAudioDriver_.reset();
    storedLaunchIncarnation_ = 0;
    if(spec.externalTempoBpm && (!spec.performanceState || !std::isfinite(*spec.externalTempoBpm) ||
       *spec.externalTempoBpm<20 || *spec.externalTempoBpm>999)) {
        error_="external tempo needs a performance generation and finite 20..999 BPM";
        return false;
    }
    const bool borrowedSnapshot = mode == LoadMode::borrowedSnapshot;
    if (borrowedSnapshot && (!store.readOnly() || sqlite3_get_autocommit(store.db().getHandle()) != 0)) {
        error_ = "offline loading needs a read-only project snapshot transaction";
        return false;
    }
    if (spec.launchAudio && spec.performanceState && !spec.exporting) {
        if (spec.launchAudio->stored()) {
            error_ = "stored launch media has a private driver and cannot be injected";
            return false;
        }
        if (!spec.launchAudio->supportsRate(spec.sampleRate)) {
            error_ = "Session clip PCM rate differs from the session rate";
            return false;
        }
        launchAudioDriver_ = std::make_unique<LaunchAudioDriver>(spec.launchAudio->view().tracks.size());
    } else if (spec.performanceState && !spec.exporting &&
               (store.db().tableExists("clip_slots") ||
                (store.readOnly() && store.schemaMajor() == kSchemaMajor && store.schemaMinor() <= kSchemaMinor))) {
        // Save As can upgrade a read-only song in place. Reserve the driver
        // before playback starts even if only the upgraded copy has slots.
        launchAudioDriver_ = std::make_unique<LaunchAudioDriver>(kMaximumStoredLaunchTracks);
        storedLaunchIncarnation_ = nextLaunchIncarnation.fetch_add(1, std::memory_order_relaxed);
    }
    launchTrackIncarnation_ = 0;
    lastSeenLaunchRun_.clear();
    launchOverflowPending_ = false;
    loader_ = std::move(loader);
    appliedSource_ = adi::appliedSource(store);
    const auto sequence = appliedSource_.sequence();
    // A staged open may yield to another owner turn. Synchronous load uses
    // the coherent playback image read in readPlayback, including a caller's
    // pinned transaction when present.
    const auto revision = mode == LoadMode::current ? gesture::detail::storeWriteStamp(store) : std::nullopt;
    if (mode == LoadMode::current && !revision) {
        error_ = "cannot capture the project revision for opening";
        return false;
    }
    // Offline rendering loads a coherent read-only project. It retains its
    // source identity without entering the editable gesture domain.
    if(!store.readOnly()) {
        observeEngineEdits();
        const auto registered=gesture::detail::registerSessionEndpoint(appliedSource_,endpoint_);
        if(!registered.ok()) {error_=registered.message;return false;}
    }
    spec_ = spec;
    automationArmed_ = spec_.automationArmed;
    if (spec_.offline || spec_.exporting) {
        if (spec_.overriddenAutomationLanes)
            overridden_ = *spec_.overriddenAutomationLanes;
        else
            overridden_.clear();
    }
    transport_.setPlaybackBlocker(!borrowedSnapshot && spec.performanceState && !spec.exporting && !spec.offline
                                      ? render::heavyJobBlocksPlayback : nullptr);
    graph_.setPrecision(spec_.precision);   // ADR-0207 d2
    graph_.setDelayCompensation(spec_.delayCompensation);
    stats_ = Stats{};
    recordingProject_ = recordingIdentity(store);
    if (!readPlayback(store))
        return false;
    if (revision && (gesture::detail::storeWriteStamp(store) != revision || appliedSource_.sequence() != sequence)) {
        error_ = "the project changed while it was opening";
        return false;
    }
    auto pending = std::make_unique<PendingLoad>();
    pending->store = &store;
    pending->owner = std::this_thread::get_id();
    pending->stamp = revision;
    pending->sequence = sequence;
    pending->borrowedSnapshot = borrowedSnapshot;
    pending->deviceRows.reserve(model_.devices.size());
    for (std::size_t index = 0; index < model_.devices.size(); ++index)
        if (!parkedDevice(model_.devices[index])) pending->deviceRows.push_back(index);
    pendingLoad_ = std::move(pending);
    return true;
}

Session::LoadProgress Session::loadProgress() const noexcept {
    if (!pendingLoad_) return {};
    const auto& pending = *pendingLoad_;
    LoadProgress result{pending.next, pending.deviceRows.size(), {}};
    if (pending.next < pending.deviceRows.size()) {
        const auto& row = model_.devices[pending.deviceRows[pending.next]];
        result.nextDevice = row.name;
        if (result.nextDevice.empty()) {
            if (const auto* ref = refFor(row)) result.nextDevice = ref->name;
        }
    }
    return result;
}

bool Session::checkLoadRevision(const Store& store) {
    if (audio::onAudioThread) return false;
    if (!pendingLoad_) {
        error_ = "no project opening is in progress";
        return false;
    }
    auto& pending = *pendingLoad_;
    if (pending.owner != std::this_thread::get_id() || pending.failed) return false;
    if (pending.borrowedSnapshot && sqlite3_get_autocommit(store.db().getHandle()) != 0) {
        pending.failed = true;
        error_ = "the offline project snapshot ended during loading";
        return false;
    }
    if (pending.store != &store || !appliedSource_.sameConnection(adi::appliedSource(store)) ||
        (pending.stamp && (appliedSource_.sequence() != pending.sequence ||
                           gesture::detail::storeWriteStamp(store) != pending.stamp))) {
        pending.failed = true;
        error_ = "the project changed while it was opening";
        return false;
    }
    return true;
}

bool Session::loadNextDevice(const Store& store) {
    if (!checkLoadRevision(store)) return false;
    auto& pending = *pendingLoad_;
    if (pending.next == pending.deviceRows.size()) return true;
    try {
        // SDK construction and state restoration stay on the owner. Only
        // offline loads hold a caller-owned read transaction across turns.
        resolveOne(store, model_.devices[pending.deviceRows[pending.next]]);
        if (!checkLoadRevision(store)) return false;
        ++pending.next;
        error_.clear();
        return true;
    } catch (const std::exception& exception) {
        pending.failed = true;
        error_ = exception.what();
        return false;
    }
}

bool Session::finishLoad(const Store& store) {
    if (!checkLoadRevision(store)) return false;
    auto& pending = *pendingLoad_;
    if (pending.next != pending.deviceRows.size()) {
        error_ = "project devices are still opening";
        return false;
    }
    try {
        // Initial device preparation uses the saved sidechain/routing flags.
        syncFlags();
        auto rackBasis = racks_.empty() ? std::vector<std::uint8_t>{} : captureRackControlBasis(store);
        loaded_ = true;
        if (!rebuild()) {
            pending.failed = true;
            return false;
        }
        if (!checkLoadRevision(store)) {
            loaded_ = false;
            return false;
        }
        appliedSequence_ = pending.stamp ? pending.sequence : appliedSource_.sequence();
        rackControlBasis_ = std::move(rackBasis);
        observeLaunchAudits(store.readOnly());
        pendingLoad_.reset();
        return true;
    } catch (const std::exception& exception) {
        pending.failed = true;
        error_ = exception.what();
        return false;
    }
}

std::optional<std::string> automationParamRef(const std::string& format, const std::string& id) {
    if (format != "clap") return id;
    std::uint32_t numeric = 0;
    if (!device::ClapDevice::paramIdFromText(id,numeric)) return {};
    return std::to_string(numeric); // ADR-0165: lane refs stay decimal for every format
}

namespace {
// What a user can move on a strip, per track: what an override compares.
struct StripValues {
    double volume = 0.0, pan = 0.0, panLeft = -1.0, panRight = 1.0;
    bool muted = false;
};
bool knownNonAutomatable(const device::DeviceInstance* instance,const std::string& parameter,bool laneReference) {
    if (!instance || !instance->loaded()) return false;
    for (std::int32_t i=0;i<instance->paramCount();++i) {
        const auto* descriptor=instance->paramAt(i);
        if (!descriptor || descriptor->missing) continue;
        const auto reference=laneReference ? automationParamRef(instance->identity().format,descriptor->id)
                                           : std::optional<std::string>{descriptor->id};
        if (reference && *reference==parameter) return !descriptor->automatable;
    }
    // Unknown and temporarily missing declarations keep their existing waiting
    // semantics. Only a live, explicit non-automatable declaration rejects it.
    return false;
}
std::map<std::pair<std::int64_t, std::string>, double> paramValues(const rows::Model& m) {
    std::map<std::pair<std::int64_t, std::string>, double> v;
    std::set<std::int64_t> clapRefs, clapDevices;
    for (const auto& reference : m.pluginRefs) if (reference.format == "clap") clapRefs.insert(reference.id);
    for (const auto& item : m.devices) {
        if (item.pluginRefId && clapRefs.contains(*item.pluginRefId)) clapDevices.insert(item.id);
        v[{item.id, std::string(kDeviceActivatorParamRef)}] = item.enabled ? 1.0 : 0.0;
    }
    for (const rows::PluginParam& p : m.pluginParams) {
        const auto ref = automationParamRef(clapDevices.contains(p.deviceId) ? "clap" : "",p.paramId);
        if (ref && *ref != kDeviceActivatorParamRef) v[{p.deviceId,*ref}] = p.normalized;
    }
    return v;
}

std::map<std::int64_t, StripValues> stripValues(const rows::Model& m) {
    std::map<std::int64_t, StripValues> v;
    for (const rows::Track& t : m.tracks) v[t.id].muted = t.muted;
    for (const rows::MixerStrip& s : m.strips) {
        v[s.trackId].volume = s.volumeDb;
        v[s.trackId].pan = s.pan;
        v[s.trackId].panLeft = s.panLeft;
        v[s.trackId].panRight = s.panRight;
    }
    return v;
}
}  // namespace

std::optional<bool> Session::refreshLocalEdit(const Store& store, const ProjectView& view) {
    using Kind = ProjectView::LocalEdit::Kind;
    const auto& delta = view.localEdit();
    const auto source = adi::appliedSource(store);
    if (!delta || !live_ || !appliedSource_.sameConnection(source) || !view.storeCurrent(store) ||
        gestureHoldsExternalTempo(gestureRuntime_) || !model_.problems.empty()) return {};
    if (delta->kind == Kind::TrackName) {
        const auto byId = [&](const rows::Track& track) { return track.id == delta->id; };
        const auto authored = std::find_if(model_.tracks.begin(), model_.tracks.end(), byId);
        const auto playback = std::find_if(playbackModel_.tracks.begin(), playbackModel_.tracks.end(), byId);
        if (authored == model_.tracks.end() || playback == playbackModel_.tracks.end()) return {};
        auto name = delta->name;
        auto playbackName = delta->name;
        authored->name.swap(name);
        playback->name.swap(playbackName);
        appliedSequence_ = source.sequence();
        error_.clear();
        return true;
    }
    if (delta->kind == Kind::Transport || !midi_ || !clipProject_ || gestureClips(gestureRuntime_) ||
        !frozenSources_.empty() || !frozenGroupChildren_.empty()) return {};
    const auto timing = std::dynamic_pointer_cast<const TimingView>(devices_.rebuildSpec().transportState);
    if (!timing) return {};
    if (!playbackModel_.controllers.empty() &&
        std::any_of(timing->midiInputRoutes.begin(), timing->midiInputRoutes.end(),
                    [](const auto& route) { return route.authoredPitchChase != nullptr; })) {
        // With controller material the MIDI compiler replaces every source.
        // An Auto route in this timing view still points at its old source's pitch chase.
        return {};
    }
    const auto byId = [&](const rows::Clip& clip) { return clip.id == delta->id && clip.kind == "midi"; };
    const auto authored = std::find_if(model_.clips.begin(), model_.clips.end(), byId);
    if (authored == model_.clips.end()) return {};
    if (delta->kind == Kind::MidiPlacement && spec_.performanceState && !spec_.exporting &&
        std::any_of(model_.tracks.begin(), model_.tracks.end(), [&](const rows::Track& track) {
            return (track.id == delta->fromTrack || track.id == delta->toTrack) && recordArmed(track) &&
                   track.monitorMode == 2 && (track.kind == "midi" || track.kind == "instrument");
        })) {
        // Auto monitoring copies the Arrangement ranges into the audio
        // timing view. A move needs those bindings rebuilt with the sources.
        return {};
    }
    try {
        auto candidate = playbackModel_;
        const auto clip = std::find_if(candidate.clips.begin(), candidate.clips.end(), byId);
        if (clip == candidate.clips.end()) return {};
        std::set<std::int64_t> affected{clip->trackId};
        std::vector<rows::Note> authoredNotes;
        if (delta->kind == Kind::MidiPlacement) {
            // A clip-local automation stream moves with the clip. Its clock
            // changes the existing full automation generation as well.
            if (authored->trackId != delta->fromTrack || clip->trackId != delta->fromTrack ||
                std::any_of(model_.automationData.begin(), model_.automationData.end(),
                            [&](const auto& data) { return data.clipId == delta->id; })) return {};
            clip->trackId = delta->toTrack;
            clip->posTicks = delta->position;
            affected.insert(delta->toTrack);
        } else {
            rows::Model material;
            rows::readClipNotes(material, store, delta->id);
            if (material.notes.empty() || !material.problems.empty()) return {};
            const auto replaceNotes = [&](std::vector<rows::Note>& notes) {
                const auto byClip = [](const rows::Note& note, std::int64_t id) { return note.clipId < id; };
                const auto first = std::lower_bound(notes.begin(), notes.end(), delta->id, byClip);
                const auto last = std::find_if(first, notes.end(), [&](const auto& note) { return note.clipId != delta->id; });
                notes.insert(notes.erase(first, last), material.notes.begin(), material.notes.end());
            };
            const auto byClipOrder = [](const rows::Note& a, const rows::Note& b) { return a.clipId < b.clipId; };
            if (!std::is_sorted(candidate.notes.begin(), candidate.notes.end(), byClipOrder) ||
                !std::is_sorted(model_.notes.begin(), model_.notes.end(), byClipOrder)) return {};
            replaceNotes(candidate.notes);
            authoredNotes = candidate.notes;
        }
        auto suspended = overridden_;
        suspended.insert(writingAutomation_.begin(), writingAutomation_.end());
        auto projected = reprojectClipGrooves(clipProject_, candidate, spec_.sampleRate, suspended);
        auto midi = std::make_shared<MidiClips>(candidate, transport_, spec_.sampleRate, midiState_,
            eventPathFor(model_, *timing), clipNoteExpressions(*projected), midi_.get(), affected,
            &clipGrooves(*projected), clipGrooveAmount(*projected));
        if (!view.storeCurrent(store)) return {};
        if (!devices_.publishSources(candidate, playbackSources(clips_.get(), midi.get(), timing))) return {};
        // The graph now owns the affected MIDI sources and the old timing.
        // No subsequent housekeeping failure can roll back that publication.
        clipProject_ = std::move(projected);
        midi_ = std::move(midi);
        if (delta->kind == Kind::MidiPlacement) {
            authored->trackId = delta->toTrack;
            authored->posTicks = delta->position;
        } else model_.notes.swap(authoredNotes);
        playbackModel_ = std::move(candidate);
        appliedSequence_ = source.sequence();
        ++stats_.rebuilds;
        error_.clear();
    } catch (const std::exception&) { return {}; }
    syncGraphPresentation();
    return true;
}

bool Session::refresh(const Store& store) {
    if(const auto handled=refreshGestureRuntime(gestureRuntime_,store))return *handled;
    error_.clear();
    if (!loaded_) {
        error_ = "no project loaded";
        return false;
    }
    const auto source = adi::appliedSource(store);
    const bool replaced = !appliedSource_.sameConnection(source);
    if (replaced) appliedSequence_ = 0;
    appliedSource_ = source;
    // Save As switched the store to its new file: a take recorded from now on is stamped with it, or
    // it would be refused as another project's when it lands (walk-A A18). A capture running at the
    // switch kept its stamp and has landed in the old file first (PD06-SAVEAS-GUARD).
    if (replaced) recordingProject_ = recordingIdentity(store);
    if (replaced && !store.readOnly()) observeEngineEdits();
    // A pending scene can defer the rebuild. The connection has already
    // changed, so the next refresh will no longer see a replacement.
    if (replaced) observeLaunchAudits(store.readOnly());
    // The Session is already registered on this connection. A committed
    // scene audit may rebuild its clock during read-only observer delivery.
    const bool sceneAuditRefresh = !replaced && externalPublishGuard_ && adi::detail::appliedDispatchActive(store);
    if(!store.readOnly() && !sceneAuditRefresh && !isGestureCommittedRefresh(gestureRuntime_)) {
        const auto registered=gesture::detail::registerSessionEndpoint(appliedSource_,endpoint_);
        if(!registered.ok()) {error_=registered.message;return false;}
    }
    if (refreshRackControls(store)) return true;
    const std::map<std::int64_t, StripValues> before = stripValues(model_);
    const std::map<std::pair<std::int64_t, std::string>, double> paramsBefore = paramValues(model_);
    std::map<std::int64_t, double> sendsBefore;
    for (const auto& route : model_.routing) if (route.kind == "send") sendsBefore[route.id] = route.gainDb;
    const auto previousClips = clipProject_;
    if (!readPlayback(store))
        return false;
    (void)applyLaunchedClipAutomationOverrides(false);
    detectGrooveOverride(previousClips.get(), clipProject_.get(), writingAutomation_, overridden_);
    // ADR-0162: an automated strip value that changed is overridden. Compared
    // BEFORE the rebuild, so the new graph already plays the manual value.
    if (stripAutomation_) {
        const std::map<std::int64_t, StripValues> after = stripValues(model_);
        for (const auto& [key, laneId] : stripAutomation_->laneFor) {
            if (overridden_.count(laneId) || writingAutomation_.count(laneId)) continue;
            const auto b = before.find(key.first);
            const auto a = after.find(key.first);
            if (b == before.end() || a == after.end()) continue;
            const bool changed = key.second == StripParam::Volume ? b->second.volume != a->second.volume
                               : key.second == StripParam::Pan    ? b->second.pan != a->second.pan
                               : key.second == StripParam::PanLeft ? b->second.panLeft != a->second.panLeft
                               : key.second == StripParam::PanRight ? b->second.panRight != a->second.panRight
                                                                  : b->second.muted != a->second.muted;
            if (changed) overridden_.insert(laneId);
        }
        std::map<std::int64_t, double> sendsAfter;
        for (const auto& route : model_.routing) if (route.kind == "send") sendsAfter[route.id] = route.gainDb;
        for (const auto& [route, laneId] : stripAutomation_->sendLaneFor) {
            if (overridden_.contains(laneId) || writingAutomation_.contains(laneId)) continue;
            const auto beforeSend = sendsBefore.find(route), afterSend = sendsAfter.find(route);
            if (beforeSend != sendsBefore.end() && afterSend != sendsAfter.end() && beforeSend->second != afterSend->second)
                overridden_.insert(laneId);
        }
    }
    // ADR-0162 for a plug-in's parameters (ADR-0165): a changed stored value --
    // an op, a knob in ADI, a gesture in the plug-in's own window turned into
    // an op by ParamOps (ADR-0124) -- overrides that parameter's lane. A row
    // that appears or disappears is a change too.
    if (deviceAutomation_) {
        const std::map<std::pair<std::int64_t, std::string>, double> paramsAfter = paramValues(model_);
        for (const auto& [key, laneId] : deviceAutomation_->laneFor) {
            if (overridden_.count(laneId) || writingAutomation_.count(laneId)) continue;
            if (key.second == kDeviceActivatorParamRef) {
                if (!deviceActivatorAvailable(key.first)) continue;
            } else if (knownNonAutomatable(instanceFor(key.first),key.second,true)) continue;
            const auto b = paramsBefore.find(key);
            const auto a = paramsAfter.find(key);
            const bool had = b != paramsBefore.end(), has = a != paramsAfter.end();
            if (had != has || (had && b->second != a->second)) overridden_.insert(laneId);
        }
    }
    stats_.skipped = 0;
    resolveNewRows(store);
    retireDepartedRows();
    syncFlags();
    auto rackBasis = racks_.empty() ? std::vector<std::uint8_t>{} : captureRackControlBasis(store);
    const bool rebuilt = rebuild();
    if (rebuilt) {
        appliedSequence_ = appliedSource_.sequence();
        rackControlBasis_ = std::move(rackBasis);
    }
    return rebuilt;
}

bool Session::sceneClockPending() const noexcept {
    return launchAudioDriver_ && preparedScene_ && preparedScene_->token > launchAudioDriver_->performedSceneToken();
}

bool Session::hasPerformedSceneClock() const noexcept {
    return (sceneTempoActive_ || !performedSignatures_.empty()) && !sceneClockPending();
}

void Session::clearSceneClock() {
    const bool keepExternal = sceneClockPending() && sceneClockRollback_ && !sceneClockRollback_->sceneTempo;
    auto externalTempo = keepExternal ? sceneClockRollback_->tempo : std::vector<rows::TempoEvent>{};
    const auto externalBpm = keepExternal ? sceneClockRollback_->externalBpm : std::optional<double>{};
    const auto externalResume = keepExternal ? sceneClockRollback_->authoredResume : std::optional<std::int64_t>{};
    if (sceneTempoActive_) {
        performedTempo_.clear();
        spec_.externalTempoBpm.reset();
        authoredResumeAt_.reset();
        sceneTempoBanks_.reset();
        sceneTempoActive_ = false;
    }
    if (keepExternal) {
        performedTempo_ = std::move(externalTempo);
        spec_.externalTempoBpm = externalBpm;
        authoredResumeAt_ = externalResume;
    }
    performedSignatures_.clear();
    preparedScene_.reset();
    sceneClockRollback_.reset();
    retireSceneClockAfterToken_ = 0;
    returnedAt_.reset();
}

bool Session::returnedClockDiscontinuous() const noexcept {
    if (!returnedAt_) return false;
    DriverClock now;
    if (!readDriverClock(now)) return false;
    // A locate starts a new revision. A loop turn preserves the revision,
    // but position and the monotonically streamed frame count diverge.
    return now.revision != returnedAt_->revision ||
        now.sample - returnedAt_->sample != now.streamedFrames - returnedAt_->streamedFrames;
}

bool Session::restoreArrangementClock(const Store& store, const std::function<bool()>& publishGuard, bool handBack) {
    if (gestureHoldsExternalTempo(gestureRuntime_) || externalPublishGuard_) return false;
    if (publishGuard && !publishGuard()) return false;
    // The elapsed prefix still belongs to the scene, but the authored
    // clock has already taken over. A repeated Back only returns clips.
    if (handBack && returnedAt_ && !sceneClockPending() && performedSignatures_.empty() &&
        !returnedClockDiscontinuous()) return true;
    // A meter-only scene or unperformed tempo scene can sit over an independent external clock.
    auto previousPlayback = playbackModel_;
    auto previousProject = clipProject_;
    auto prior = SceneClockRollback{performedTempo_, performedSignatures_, sceneTempoBanks_,
        spec_.externalTempoBpm, authoredResumeAt_, sceneTempoActive_, returnedAt_};
    auto staged = preparedScene_;
    const bool pending = sceneClockPending();
    const bool playedTempo = pending ? sceneClockRollback_ && sceneClockRollback_->sceneTempo : prior.sceneTempo;
    DriverClock position;
    const bool playedMeter = pending ? sceneClockRollback_ && !sceneClockRollback_->signatures.empty()
                                     : !prior.signatures.empty();
    if (handBack && (playedTempo || playedMeter) && !readDriverClock(position)) return false;
    // clearSceneClock still needs the rollback's external tempo history.
    auto rollback = sceneClockRollback_;
    const auto previousRetireAfter = retireSceneClockAfterToken_;
    clearSceneClock();
    if (handBack && position.playing) preparingClockReturn_ = tickAtSample(position.sample);
    if (preparingClockReturn_ && playedTempo) {
        // The position is in samples of the performed map. Keep its prefix
        // so that this very sample still means the same beat. playbackTempo
        // rejoins the authored curve (including its original span) here.
        const auto& heard = pending ? *rollback : prior;
        performedTempo_ = heard.tempo;
        authoredResumeAt_ = heard.authoredResume ? heard.authoredResume : preparingClockReturn_;
        if (heard.authoredResume && !playedMeter) preparingClockReturn_.reset();
        sceneTempoActive_ = true;
        returnedAt_ = position;
    }
    externalPublishGuard_ = &publishGuard;
    bool restored = false;
    try { restored = refresh(store); }
    catch (const std::exception& failure) { error_ = failure.what(); }
    catch (...) { error_ = "could not restore Arrangement clock"; }
    preparingClockReturn_.reset();
    externalPublishGuard_ = nullptr;
    if (!restored) {
        playbackModel_ = std::move(previousPlayback);
        clipProject_ = std::move(previousProject);
        performedTempo_ = std::move(prior.tempo);
        performedSignatures_ = std::move(prior.signatures);
        sceneTempoBanks_ = std::move(prior.banks);
        spec_.externalTempoBpm = prior.externalBpm;
        authoredResumeAt_ = prior.authoredResume;
        sceneTempoActive_ = prior.sceneTempo;
        preparedScene_ = std::move(staged);
        sceneClockRollback_ = std::move(rollback);
        retireSceneClockAfterToken_ = previousRetireAfter;
        returnedAt_ = prior.returnedAt;
    }
    return restored;
}

bool Session::auditionTakeLane(const Store& store, std::int64_t track, std::int64_t lane) {
    if (audio::onAudioThread)
        return false;
    if (!loaded_ || !spec_.performanceState || spec_.exporting ||
        !appliedSource_.sameConnection(adi::appliedSource(store)) || gestureHoldsExternalTempo(gestureRuntime_)) {
        error_ = "take audition needs the current live project with no active edit gesture";
        return false;
    }
    const auto trackRow = std::ranges::find(model_.tracks, track, &rows::Track::id);
    if (trackRow == model_.tracks.end() ||
        (trackRow->kind != "audio" && trackRow->kind != "midi" && trackRow->kind != "instrument")) {
        error_ = "that track has no take lanes";
        return false;
    }
    if (lane != 0 && (frozenSources_.contains(track) || frozenGroupChildren_.contains(track) ||
        std::none_of(model_.lanes.begin(), model_.lanes.end(), [track, lane](const auto& candidate) {
            return candidate.trackId == track && candidate.id == lane && candidate.kind == "take" && !candidate.muted;
        }))) {
        error_ = "that take lane cannot be auditioned";
        return false;
    }
    const auto prior = auditionedTakeLane(track).value_or(0);
    error_.clear();
    if (prior == lane)
        return true;
    auto previousAuditions = auditionedTakeLanes_;
    auto previousProject = clipProject_;
    auto previousClips = clips_;
    auto previousMidi = midi_;
    auto previousStripAutomation = stripAutomation_;
    auto previousDeviceAutomation = deviceAutomation_;
    auto previousBindings = devices_.rebuildSpec();
    if (lane != 0)
        auditionedTakeLanes_[track] = lane;
    else
        auditionedTakeLanes_.erase(track);
    auto previousPlayback = std::move(playbackModel_);
    try {
        if (refresh(store)) return true;
    } catch (const std::exception& failure) {
        error_ = failure.what();
    } catch (...) {
        error_ = "take audition preparation failed";
    }
    // A refused rebuild leaves the former graph published. Keep its source
    // image on the owner too so a subsequent rebuild uses the same selection.
    auditionedTakeLanes_ = std::move(previousAuditions);
    playbackModel_ = std::move(previousPlayback);
    clipProject_ = std::move(previousProject);
    clips_ = std::move(previousClips);
    midi_ = std::move(previousMidi);
    stripAutomation_ = std::move(previousStripAutomation);
    deviceAutomation_ = std::move(previousDeviceAutomation);
    devices_.attachHost(graph_, std::move(previousBindings));
    return false;
}

std::optional<std::int64_t> Session::auditionedTakeLane(std::int64_t track) const noexcept {
    const auto audition = auditionedTakeLanes_.find(track);
    if (audition == auditionedTakeLanes_.end()) return std::nullopt;
    return audition->second;
}

bool Session::setExternalTempo(const Store& store, std::optional<double> bpm,
                               const std::function<bool()>& publishGuard, std::int64_t primeTick) {
    if (audio::onAudioThread) return false;
    if (!loaded_ || !spec_.performanceState || primeTick < 0 ||
        (bpm && (!std::isfinite(*bpm) || *bpm < 20 || *bpm > 999))) {
        error_ = "external tempo needs a loaded performance session and finite 20..999 BPM";
        return false;
    }
    if (gestureHoldsExternalTempo(gestureRuntime_)) {
        error_ = "external tempo waits for the active gesture";
        return false;
    }
    if (sceneClockPending()) {
        error_ = "external tempo waits for the committed Session scene boundary";
        return false;
    }
    auto previousPlayback = playbackModel_;
    auto previousProject = clipProject_;
    const auto previousBpm = spec_.externalTempoBpm;
    auto previousHistory = performedTempo_;
    const auto previousResume = authoredResumeAt_;
    auto previousBanks = std::exchange(sceneTempoBanks_, std::nullopt);
    spec_.externalTempoBpm = bpm;
    performedTempo_.clear();
    authoredResumeAt_.reset();
    primeExternalAt_ = primeTick;
    primeExternalFollowDriver_ = false;
    externalPublishGuard_ = &publishGuard;
    bool ok = false;
    try { ok = refresh(store); }
    catch (const std::exception& failure) { error_ = failure.what(); }
    catch (...) { error_ = "external tempo preparation failed"; }
    externalPublishGuard_ = nullptr;
    primeExternalAt_.reset();
    if (!ok) {
        playbackModel_ = std::move(previousPlayback);
        clipProject_ = std::move(previousProject);
        spec_.externalTempoBpm = previousBpm;
        performedTempo_ = std::move(previousHistory);
        authoredResumeAt_ = previousResume;
        sceneTempoBanks_ = std::move(previousBanks);
    } else {
        sceneTempoActive_ = false;
        returnedAt_.reset();
    }
    return ok;
}

bool Session::setExternalTempoAt(const Store& store, std::optional<double> bpm, std::int64_t tick,
                                 const std::function<bool()>& publishGuard) {
    if (audio::onAudioThread) return false;
    if (sceneClockPending()) {
        error_ = "external tempo waits for the committed Session scene boundary";
        return false;
    }
    auto previousBanks = std::exchange(sceneTempoBanks_, std::nullopt);
    if (applyPerformedTempoAt(store, bpm, tick, publishGuard)) {
        sceneTempoActive_ = false;
        returnedAt_.reset();
        return true;
    }
    sceneTempoBanks_ = std::move(previousBanks);
    return false;
}

bool Session::pollExternalTempo(const Store& store, std::optional<double> bpm, std::int64_t tick, bool reset,
                                std::uint64_t serial, const std::function<bool()>& publishGuard,
                                const std::function<bool()>& sourceCurrent) {
    if (audio::onAudioThread || !serial || !publishGuard || !sourceCurrent || !publishGuard()) return false;
    if (!liveTempoPrime_) liveTempoPrime_ = std::make_unique<LiveTempoPrime>();
    auto& worker = *liveTempoPrime_;
    if (const auto* work = worker.current.get()) {
        const auto source = adi::appliedSource(store);
        if (work->serial != serial || work->tick != tick || work->bpm != bpm || work->reset != reset ||
            work->rebuilds != stats_.rebuilds || !work->source.sameConnection(source) ||
            work->sequence != source.sequence()) {
            worker.cancel();
        } else if (!work->done.load(std::memory_order_acquire)) {
            return false;
        } else if (!work->error.empty()) {
            error_ = work->error;
            return false;
        }
    }
    struct ClearRequest {
        std::uint64_t& serial;
        const std::function<bool()>*& sourceGuard;
        ~ClearRequest() { serial = 0; sourceGuard = nullptr; }
    } clear{polledTempoSerial_, externalSourceGuard_};
    polledTempoSerial_ = serial;
    externalSourceGuard_ = &sourceCurrent;
    // A ready candidate can still be superseded during graph preparation.
    // Keep the owner bindings in step with the still-playing graph on refusal.
    auto previousClips = clips_;
    auto previousMidi = midi_;
    auto previousStrips = stripAutomation_;
    auto previousDevices = deviceAutomation_;
    auto previousBindings = worker.current ? std::optional{devices_.rebuildSpec()} : std::nullopt;
    const bool ok = reset ? setExternalTempo(store, bpm, publishGuard, tick)
                          : setExternalTempoAt(store, bpm, tick, publishGuard);
    if (ok) worker.cancel();
    else if (previousBindings) {
        clips_ = std::move(previousClips);
        midi_ = std::move(previousMidi);
        stripAutomation_ = std::move(previousStrips);
        deviceAutomation_ = std::move(previousDevices);
        // rebuild() bound the strips, the devices and the cue monitor to the
        // refused candidate's automation. Bind them back: a rebuild the device
        // host starts by itself would otherwise play that automation under the
        // tempo that stayed.
        bindOwnerNodes();
        devices_.attachHost(graph_, std::move(*previousBindings));
    }
    return ok;
}

std::optional<Session::ExternalTempoCandidateForTest> Session::externalTempoCandidateForTest() const noexcept {
    if (!liveTempoPrime_ || !liveTempoPrime_->current) return std::nullopt;
    const auto& work = *liveTempoPrime_->current;
    const bool done = work.done.load(std::memory_order_acquire);
    return ExternalTempoCandidateForTest{work.serial, done && work.error.empty()};
}

void Session::cancelExternalTempo(std::uint64_t serial) noexcept {
    if (audio::onAudioThread || !liveTempoPrime_ || !liveTempoPrime_->current) return;
    if (liveTempoPrime_->current->serial == serial) liveTempoPrime_->cancel();
}

bool Session::applyPerformedTempoAt(const Store& store, std::optional<double> bpm, std::int64_t tick,
                                    const std::function<bool()>& publishGuard) {
    if (!loaded_ || !spec_.performanceState || tick < 0 ||
        (bpm && (!std::isfinite(*bpm) || *bpm < 20 || *bpm > 999))) {
        error_ = "performed tempo needs a loaded performance session, nonnegative tick and finite 20..999 BPM";
        return false;
    }
    if (gestureHoldsExternalTempo(gestureRuntime_)) {
        error_ = "external tempo waits for the active gesture";
        return false;
    }
    const auto split = std::lower_bound(playbackModel_.tempo.begin(), playbackModel_.tempo.end(), tick,
        [](const auto& event, auto at) { return event.posTicks < at; });
    std::vector<rows::TempoEvent> candidate(playbackModel_.tempo.begin(), split);
    if (!candidate.empty() && split != playbackModel_.tempo.end() && candidate.back().curve != 0)
        candidate.back().rampSpan = tempoSpan(candidate.back(), *split);
    if (candidate.empty() && tick > 0) {
        // Before the first stored point the shared clock holds its BPM.
        const auto firstBpm = TempoMap::fromRows(playbackModel_.tempo).bpmAt(0);
        candidate.push_back({0, firstBpm, 0, 0});
    }
    if (bpm) candidate.push_back({tick, *bpm, 0, 0});
    else appendAuthoredTempo(candidate, model_.tempo, tick);
    if (candidate.size() > 4096) {
        error_ = "performed tempo history exceeds 4096 boundaries";
        return false;
    }
    auto previousPlayback = playbackModel_;
    auto previousProject = clipProject_;
    const auto previousBpm = spec_.externalTempoBpm;
    auto previousHistory = std::move(performedTempo_);
    const auto previousResume = authoredResumeAt_;
    spec_.externalTempoBpm = bpm;
    performedTempo_ = std::move(candidate);
    authoredResumeAt_ = bpm ? std::nullopt : std::optional<std::int64_t>{tick};
    primeExternalAt_ = tick;
    primeExternalFollowDriver_ = true;
    externalPublishGuard_ = &publishGuard;
    bool ok = false;
    try { ok = refresh(store); }
    catch (const std::exception& failure) { error_ = failure.what(); }
    catch (...) { error_ = "external tempo preparation failed"; }
    externalPublishGuard_ = nullptr;
    primeExternalAt_.reset();
    if (!ok) {
        playbackModel_ = std::move(previousPlayback);
        clipProject_ = std::move(previousProject);
        spec_.externalTempoBpm = previousBpm;
        performedTempo_ = std::move(previousHistory);
        authoredResumeAt_ = previousResume;
    }
    return ok;
}

bool Session::prepareSceneLaunch(const Store& store, std::int64_t scene, std::int64_t tick, float velocity) {
    if (audio::onAudioThread) return false;
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    const auto* clock = timing && timing->launchAudio ? timing->launchAudio->sceneClock(scene) : nullptr;
    if (!loaded_ || !launchAudioDriver_ || !clock || !appliedSource_.sameConnection(adi::appliedSource(store)) ||
        tick < 0 || !std::isfinite(velocity) || velocity < 0.0f || velocity > 1.0f ||
        gestureHoldsExternalTempo(gestureRuntime_)) {
        error_ = "a committed launch needs a loaded scene clock, project, boundary and normalized velocity";
        return false;
    }
    if (sceneClockPending()) {
        error_ = "wait for the committed Session scene boundary";
        return false;
    }
    const auto grid = timing->settings.launchQuantization.value_or(timing->launchAudio->globalQuantization());
    const auto sample = timing->sampleForTick(tick);
    const auto arrangementLoops = [&](const DriverClock& position) {
        return position.loopEnd > position.loopBegin ||
            (timing->settings.hasLoop && timing->settings.loopEnabled && position.sample < timing->loopEnd);
    };
    DriverClock origin;
    if (launch_quantize::nextGridTick(tick, grid, timing->signatures) != tick ||
        sample == std::numeric_limits<std::int64_t>::max() || !readDriverClock(origin) ||
        origin.sample > sample || arrangementLoops(origin)) {
        error_ = "the Session scene boundary must be reachable on the current Global grid without an Arrangement loop";
        return false;
    }
    const auto bpm = clock->bpm;
    auto signature = clock->signature;
    auto nextBanks = sceneTempoBanks_;
    const auto hasAudio = [&](const rows::Clip& clip) {
        return clip.kind == "audio" && !clip.muted && timing->launchAudio->hasTrack(clip.trackId);
    };
    const auto followsSceneTempo = [&](const LaunchAudioProject& project) {
        return project.stored() && std::ranges::all_of(model_.slotClips, [&](const rows::Clip& clip) {
            if (!hasAudio(clip)) return true;
            const auto* source=project.clip(clip.id);
            return source && source->followsTempo();
        });
    };
    bool keepStreamingBank = false;
    bool missingWorkerLegato = false;
    std::vector<std::int64_t> workerLegatoTargets;
    constexpr auto legatoReadinessError = "a tempo scene needs the Legato R3 target's complete bounded playback window";
    const LaunchAudioProject* mixedBefore = nullptr;
    std::vector<std::int64_t> continuingWarp;
    std::vector<std::int64_t> retainedWarp;
    std::vector<std::int64_t> retainedPinned;
    std::vector<std::int64_t> retainedNative;
    std::vector<std::int64_t> nativeTracks;
    bool changedNative = false;
    bool missingNative = false;
    std::optional<std::int64_t> missingWarp;
    std::optional<std::int64_t> changedWarp;
    std::optional<std::int64_t> missingPin;
    std::optional<std::int64_t> changedPin;
    if (bpm && tick > 0) {
        const auto& before = timing->launchAudio->mediaAt(sample - 1);
        if ((*bpm != before->bpm() || *bpm != timing->tempo.bpmAt(tick)) &&
            std::ranges::any_of(model_.slotClips, hasAudio)) {
            keepStreamingBank = followsSceneTempo(*before);
            if (keepStreamingBank) {
                // The performed clock carries the same prefix and the new
                // tempo after the scene. Resident Warp keeps its source
                // phase and run identity on that clock.
                nextBanks.reset();
            } else {
                const auto view = before->view();
                const auto continuesWarp = [&](std::int64_t id) {
                    const auto* source = before->clip(id);
                    if (!source || !source->followsTempo()) return false;
                    continuingWarp.push_back(id);
                    return true;
                };
                const auto needsRestart = [&](const rows::Clip& clip) {
                    if (!hasAudio(clip)) return false;
                    const auto cell = std::ranges::find_if(view.slots, [&](const LaunchSlot& slot) {
                        return slot.track == clip.trackId && slot.scene == scene;
                    });
                    if (cell == view.slots.end()) return false;
                    if (!cell->clip) {
                        if (cell->hasStop) return false;
                        const auto old = std::ranges::find(view.slots,clip.id,&LaunchSlot::clip);
                        if (old != view.slots.end() && old->physicalFrames > 0 && before->clip(clip.id) &&
                            (!pinnedLegatoLoop(*old) || hasCompletePhysicalWindow(*before,*old))) {
                            retainedPinned.push_back(clip.id);
                            return false;
                        }
                        if (old != view.slots.end() && unpinnedNativeOneShot(*before,*old)) {
                            retainedNative.push_back(clip.id);
                            nativeTracks.push_back(clip.trackId);
                            return false;
                        }
                        if (!continuesWarp(clip.id)) return true;
                        retainedWarp.push_back(clip.id);
                        return false;
                    }
                    if (!cell->legato) return false;
                    if (continuesWarp(cell->clip)) return false;
                    if (pinnedLegatoTarget(*cell,scene)) return !hasCompletePhysicalWindow(*before,*cell);
                    const auto* target = before->clip(cell->clip);
                    if (!target || target->latencySamples() == 0) return true;
                    if (!target->allWorkerPhasesPrimed()) {
                        missingWorkerLegato = true;
                        return true;
                    }
                    if (std::ranges::find(workerLegatoTargets,cell->clip) == workerLegatoTargets.end())
                        workerLegatoTargets.push_back(cell->clip);
                    return false;
                };
                const auto since = sceneTempoBanks_ ? sceneTempoBanks_->tick : 0;
                if (!before->stored() || (since && origin.sample < timing->sampleForTick(since)) ||
                    std::ranges::any_of(timing->tempo.events, [&](const TempoEvent& event) {
                        return event.posTicks > since && event.posTicks < tick && event.bpm != before->bpm();
                    }) || std::ranges::any_of(model_.slotClips, needsRestart)) {
                    error_ = missingWorkerLegato ? legatoReadinessError :
                        "a tempo scene needs fixed-tempo source audio and a Stop or non-legato clip on each audio track";
                    return false;
                }
                std::ranges::sort(continuingWarp);
                const auto uniqueEnd = std::unique(continuingWarp.begin(),continuingWarp.end());
                continuingWarp.erase(uniqueEnd,continuingWarp.end());
                // Retain clock history for ordinary resident clips. A paged,
                // continuing Warp, worker, or physical Legato run instead
                // needs the exact outgoing source and phase across the cut.
                const bool retainHistory = !before->hasPagedAudio() && continuingWarp.empty() &&
                    workerLegatoTargets.empty() && retainedPinned.empty() &&
                    std::ranges::none_of(view.slots, [&](const LaunchSlot& slot) { return pinnedLegatoTarget(slot,scene); });
                if (!nativeTracks.empty()) {
                    if (launchAudioDriver_->sourceEditReserved()) {
                        error_ = "a tempo scene cannot retain a clip while a live source replacement is reserved";
                        return false;
                    }
                    LaunchStatusHeader status;
                    if (!launchAudioDriver_->regionEditsSettled(status,nativeTracks)) {
                        std::vector<LaunchTrackStatus> tracks(kMaximumStoredLaunchTracks);
                        if (!readLaunchStatus(tracks,status) || status.incarnation != before->incarnation() ||
                            !launchAudioDriver_->regionEditsSettled(status,nativeTracks) ||
                            std::ranges::any_of(std::span(tracks).first(status.trackCount),[&](const auto& track) {
                                return track.hasLiveRegion && before->clip(track.clip) &&
                                    std::ranges::find(nativeTracks,track.track) != nativeTracks.end();
                            })) {
                            error_ = "a tempo scene needs unedited playback bounds on retained Session clips";
                            return false;
                        }
                    }
                }
                if (retainHistory) {
                    auto periods = nextBanks && !nextBanks->periods.empty() && nextBanks->periods.front().posTicks == 0
                        ? nextBanks->periods : std::vector<TempoEvent>{{since,before->bpm(),0}};
                    periods.push_back({tick,*bpm,0});
                    nextBanks = SceneTempoBanks{{},tick,*bpm,{},std::move(periods)};
                } else {
                    mixedBefore = before.get();
                    nextBanks = SceneTempoBanks{before,tick,*bpm,continuingWarp,{}};
                }
            }
        }
    } else if (bpm) {
        nextBanks.reset();
    }
    // The candidate already carries this exact scene action. Publication is
    // the only admission point: a full audit queue cannot orphan the clock.
    const auto maxFrames = timing->spec.maxFrames;
    const std::function<bool()> guard = [&] {
        // A ratio or memory bound in the retimed clock may refuse a source.
        // Leave the old graph playing rather than publish an incomplete bank.
        if (keepStreamingBank && (!storedLaunchProject_ || !followsSceneTempo(*storedLaunchProject_))) return false;
        if (std::ranges::any_of(workerLegatoTargets,[&](const auto id) {
                const auto* target = storedLaunchProject_ ? storedLaunchProject_->clip(id) : nullptr;
                return !target || !target->allWorkerPhasesPrimed();
            })) {
            missingWorkerLegato = true;
            return false;
        }
        for (const auto id : continuingWarp) {
            const auto* target = storedLaunchProject_ ? storedLaunchProject_->clip(id) : nullptr;
            if (!target || !target->allWarpPhasesPrimed()) {
                missingWarp = id;
                return false;
            }
        }
        if (mixedBefore && !retainedNative.empty()) {
            changedNative = !timing->launchSource || !storedLaunchSource_ ||
                !sameLaunchSource(*timing->launchSource,*storedLaunchSource_) || !launchFilesCurrent(*storedLaunchSource_);
            if (changedNative || !storedLaunchProject_) return false;
            const auto from = mixedBefore->view();
            const auto to = storedLaunchProject_->view();
            for (const auto id : retainedNative) {
                const auto oldSlot = std::ranges::find(from.slots,id,&LaunchSlot::clip);
                if (oldSlot == from.slots.end() || !sameNativeOneShotWindow(*mixedBefore,*oldSlot,*storedLaunchProject_,
                        sceneCell(to,oldSlot->track,oldSlot->scene))) {
                    missingNative = true;
                    return false;
                }
            }
        }
        if (mixedBefore && (!retainedWarp.empty() || !retainedPinned.empty())) {
            const auto before = mixedBefore->view().slots;
            const auto after = storedLaunchProject_ ? storedLaunchProject_->view().slots : std::span<const LaunchSlot>{};
            // No Stop may retain any slot on this track after a queued or
            // Follow action. Its live gain belongs to the old source baseline.
            const bool sameBank = timing->launchSource && storedLaunchSource_ &&
                sameStoredLaunchSources(*timing->launchSource,*storedLaunchSource_);
            if (!retainedPinned.empty() && !sameBank) {
                changedPin = retainedPinned.front();
                return false;
            }
            for (const auto id : retainedPinned) {
                const auto oldSlot = std::ranges::find(before,id,&LaunchSlot::clip);
                const auto newSlot = std::ranges::find(after,id,&LaunchSlot::clip);
                const auto* oldSource = mixedBefore->clip(id);
                const auto* newSource = storedLaunchProject_ ? storedLaunchProject_->clip(id) : nullptr;
                if (oldSlot == before.end() || newSlot == after.end() || !oldSource || !newSource ||
                    !samePhysicalWindow(*oldSlot,*newSlot) || oldSource->pageReader() != newSource->pageReader() ||
                    (pinnedLegatoLoop(*oldSlot) && !hasCompletePhysicalWindow(*storedLaunchProject_,*newSlot))) {
                    missingPin = id;
                    return false;
                }
            }
            for (const auto id : retainedWarp) {
                const auto oldSlot = std::ranges::find(before,id,&LaunchSlot::clip);
                const auto newSlot = std::ranges::find(after,id,&LaunchSlot::clip);
                if (oldSlot == before.end() || newSlot == after.end() ||
                    oldSlot->track != newSlot->track || oldSlot->startTick != newSlot->startTick ||
                    oldSlot->endTick != newSlot->endTick || oldSlot->loopStartTick != newSlot->loopStartTick ||
                    oldSlot->loopEndTick != newSlot->loopEndTick) {
                    missingWarp = id;
                    return false;
                }
                if (!sameBank && (!timing->launchSource || !storedLaunchSource_ ||
                    !sameStoredWarpSource(*timing->launchSource,*storedLaunchSource_,id))) {
                    changedWarp = id;
                    return false;
                }
            }
        }
        DriverClock latest;
        return readDriverClock(latest) && latest.revision == origin.revision && latest.sample <= sample &&
            !arrangementLoops(latest) && (!latest.playing || sample - latest.sample >= maxFrames);
    };
    const auto previousScene = preparedScene_;
    const auto previousBanks = sceneTempoBanks_;
    auto previousSignatures = performedSignatures_;
    auto previousClock = SceneClockRollback{performedTempo_, previousSignatures, previousBanks,
        spec_.externalTempoBpm, authoredResumeAt_, sceneTempoActive_, returnedAt_};
    auto staged = std::make_shared<const PreparedSceneLaunch>(PreparedSceneLaunch{scene, tick, velocity,
        ++preparedSceneToken_, bpm.value_or(0), signature ? static_cast<std::int32_t>(signature->numerator) : 0,
        signature ? static_cast<std::int32_t>(signature->denominator) : 0});
    if (signature) {
        auto meters = timing->signatures;
        std::erase_if(meters, [&](const rows::TimeSignature& event) { return event.posTicks >= tick; });
        signature->posTicks = tick;
        meters.push_back(*signature);
        performedSignatures_ = std::move(meters);
    }
    preparedScene_ = std::move(staged);
    sceneTempoBanks_ = std::move(nextBanks);
    bool admitted = false;
    if (bpm)
        admitted = applyPerformedTempoAt(store, bpm, tick, guard);
    else {
        primeExternalAt_ = tick;
        primeExternalFollowDriver_ = true;
        externalPublishGuard_ = &guard;
        try { admitted = refresh(store); }
        catch (const std::exception& failure) { error_ = failure.what(); }
        catch (...) { error_ = "Session scene meter preparation failed"; }
        externalPublishGuard_ = nullptr;
        primeExternalAt_.reset();
    }
    if (!admitted) {
        performedSignatures_ = std::move(previousSignatures);
        preparedScene_ = previousScene;
        sceneTempoBanks_ = previousBanks;
        if (missingWorkerLegato) error_ = legatoReadinessError;
        else if (changedNative) error_ = "a Session scene clock needs its current launch source image";
        else if (missingNative) error_ = "a retained Session clip needs the same native frame window across tempo banks";
        else if (missingWarp) error_ = "Session clips#" + std::to_string(*missingWarp) +
                                       ": a continuing tempo scene needs the same Warp region and warm source pages";
        else if (changedWarp) error_ = "Session clips#" + std::to_string(*changedWarp) +
                                       ": No Stop needs unchanged Warp source audio and clip gain at the scene tempo";
        else if (missingPin) error_ = "Session clips#" + std::to_string(*missingPin) +
                                      ": No Stop needs the same physical region and ready unwarped source";
        else if (changedPin) error_ = "Session clips#" + std::to_string(*changedPin) +
                                      ": No Stop needs unchanged unwarped source audio and clip gain at the scene tempo";
        else if (keepStreamingBank && storedLaunchProject_ && !followsSceneTempo(*storedLaunchProject_) && !launchProblems_.empty())
            error_ = launchProblems_.front();
    } else {
        if (bpm) sceneTempoActive_ = true;
        sceneClockRollback_ = std::move(previousClock);
        retireSceneClockAfterToken_ = 0;
        returnedAt_.reset();
    }
    return admitted;
}

bool Session::cancelPreparedScene(const Store& store, std::int64_t scene) {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing || !sceneClockRollback_ || !preparedScene_ || preparedScene_->scene != scene) return false;
    const auto staged = preparedScene_;
    const auto sample = timing->sampleForTick(staged->tick);
    const auto maxFrames = timing->spec.maxFrames;
    DriverClock origin;
    if (!readDriverClock(origin)) return false;
    const std::function<bool()> guard = [&] {
        DriverClock latest;
        return launchAudioDriver_->performedSceneToken() < staged->token && readDriverClock(latest) &&
            latest.revision == origin.revision && latest.sample <= sample &&
            (!latest.playing || sample - latest.sample >= maxFrames);
    };
    if (!guard()) return false;
    auto& prior = *sceneClockRollback_;
    performedTempo_.swap(prior.tempo);
    performedSignatures_.swap(prior.signatures);
    std::swap(sceneTempoBanks_, prior.banks);
    std::swap(spec_.externalTempoBpm, prior.externalBpm);
    std::swap(authoredResumeAt_, prior.authoredResume);
    std::swap(sceneTempoActive_, prior.sceneTempo);
    preparedScene_.reset();
    primeExternalAt_ = staged->tick;
    primeExternalFollowDriver_ = true;
    externalPublishGuard_ = &guard;
    bool canceled = false;
    try { canceled = refresh(store); }
    catch (const std::exception& failure) { error_ = failure.what(); }
    catch (...) { error_ = "Session scene cancellation failed"; }
    externalPublishGuard_ = nullptr;
    primeExternalAt_.reset();
    if (!canceled) {
        performedTempo_.swap(prior.tempo);
        performedSignatures_.swap(prior.signatures);
        std::swap(sceneTempoBanks_, prior.banks);
        std::swap(spec_.externalTempoBpm, prior.externalBpm);
        std::swap(authoredResumeAt_, prior.authoredResume);
        std::swap(sceneTempoActive_, prior.sceneTempo);
        preparedScene_ = staged;
    } else {
        returnedAt_ = prior.returnedAt;
        sceneClockRollback_.reset();
    }
    return canceled;
}

void Session::setSourcesFor(SourceFn fn) { sources_ = std::move(fn); }

bool Session::setAudioMonitorInputs(std::span<const RecordingTarget> targets) {
    if (!loaded_) {
        error_ = "audio monitoring needs a loaded project";
        return false;
    }
    decltype(monitorInputs_) selected;
    for (const auto& source : targets) {
        const auto track = std::find_if(model_.tracks.begin(), model_.tracks.end(),
            [&](const rows::Track& t) { return t.id == source.trackId && t.kind == "audio"; });
        const auto& channels = source.channels;
        if (track == model_.tracks.end() || channels.empty() || channels.size() > 2 ||
            channels.front() >= 64 || channels.back() >= 64 ||
            (channels.size() == 2 && channels.front() == channels.back())) {
            error_ = "audio monitoring needs an audio track and one input channel or a distinct pair";
            return false;
        }
        if (!selected.emplace(source.trackId, std::array{static_cast<std::int32_t>(channels.front()),
                                                       static_cast<std::int32_t>(channels.back())}).second) {
            error_ = "duplicate audio monitor input for the same track";
            return false;
        }
    }
    if (selected == monitorInputs_) {
        error_.clear();
        return true;
    }
    monitorInputs_.swap(selected);
    if (rebuild()) return true;
    const auto failure = error_;
    monitorInputs_.swap(selected);
    (void)rebuild();
    error_ = failure;
    return false;
}

std::int32_t Session::feedbackTrip(std::int64_t routingId) {
    FeedbackLoop* loop = strips_.loopFor(routingId);
    SendNode* send = strips_.sendFor(routingId);
    Graph* g = graph_.currentGraph();
    if (loop == nullptr || send == nullptr || g == nullptr) return -1;
    const NodeId sendAt = g->find(*send);
    if (sendAt == kInvalidNode || g->find(loop->reader()) == kInvalidNode) return -1;
    std::int64_t trackId = 0;
    for (const rows::Routing& r : model_.routing)
        if (r.id == routingId) trackId = r.srcId;
    // The send's arrival is when its tap's output is ready; the chain's first
    // node takes the junction's output as it is, so its arrival is the
    // junction's. Every return's chain has its strip, so it has a first node.
    const std::vector<Node*> chain = trackChain(trackId);
    const NodeId first = chain.empty() ? kInvalidNode : g->find(*chain.front());
    if (first == kInvalidNode) return -1;
    return loop->delay() + g->arrivalOf(sendAt) - g->arrivalOf(first);
}

// ---------------------------------------------------------------------------
// The scope's taps (ADR-0175)
// ---------------------------------------------------------------------------

std::shared_ptr<const ScopeTap> Session::openScope(std::int64_t trackId, double seconds, ScopePoint point) {
    if (strips_.stripFor(trackId) == nullptr || !std::isfinite(seconds) || seconds <= 0 ||
        point == ScopePoint::DeviceInput || point == ScopePoint::DeviceOutput) return {};
    const ScopeSource source{trackId, point, 0};
    // Preserve the legacy idempotent open contract: repeat calls keep the first
    // demand, even if a caller omits its earlier custom history argument.
    scopeRuntime_->legacy.try_emplace(source, seconds);
    attachTaps();
    const auto it = scopeRuntime_->bySource.find(source);
    return it != scopeRuntime_->bySource.end() ? it->second : nullptr;
}

void Session::closeScope(std::int64_t trackId, ScopePoint point) {
    if (scopeRuntime_->legacy.erase({trackId, point, 0}) != 0) attachTaps();
}

ScopeLease Session::requestScope(const ScopeRequest& request) {
    if (request.source.track <= 0 || !std::isfinite(request.seconds) || request.seconds <= 0 ||
        !std::isfinite(request.seconds * spec_.sampleRate) ||
        request.seconds * spec_.sampleRate > static_cast<double>(std::int64_t{1} << 24)) return {};
    const bool device = request.source.point == ScopePoint::DeviceInput ||
                        request.source.point == ScopePoint::DeviceOutput;
    if (device != (request.source.device > 0)) return {};
    auto state = std::make_shared<ScopeLease::State>();
    const auto id = ++scopeRuntime_->next;
    state->release = [this, id] {
        scopeRuntime_->requests.erase(id);
        attachTaps();
    };
    scopeRuntime_->requests.emplace(id, ScopeRuntime::Request{request.source, request.seconds, state});
    try { attachTaps(); }
    catch (...) { scopeRuntime_->requests.erase(id); throw; }
    return ScopeLease(std::move(state));
}

std::size_t Session::collectScopeTaps() {
    if (scopeRuntime_->dirty) attachTaps();
    return scopeRuntime_->collect();
}
Session::ScopeStats Session::scopeStats() const {
    return {scopeRuntime_->requests.size() + scopeRuntime_->legacy.size(),
            scopeRuntime_->groups.size(), scopeRuntime_->publisher.retainedCount(),
            scopeRuntime_->deferred ? std::size_t{1} : std::size_t{0}, scopeRuntime_->awaitingAudio()};
}
void Session::beginScopeRead() noexcept { scopeRuntime_->adopt(); }

void Session::attachTaps() {
    scopeRuntime_->dirty = true;
    struct Demand {
        std::shared_ptr<Node::ScopePorts> ports;
        std::shared_ptr<const void> identity;
        double seconds = 0;
        std::int32_t latency = 0;
    };
    std::map<ScopeRuntime::PortKey, Demand> desired;
    std::map<ScopeSource, ScopeRuntime::PortKey> resolved;
    Graph* graph = graph_.currentGraph();
    const auto add = [&](const ScopeSource& source, double seconds) {
        auto* strip = strips_.stripFor(source.track);
        if (!strip || !graph) return;
        Node* node = strip;
        bool output = source.point == ScopePoint::PostFader;
        std::shared_ptr<const void> identity;
        if (source.point == ScopePoint::DeviceInput || source.point == ScopePoint::DeviceOutput) {
            const auto* entry = entryFor(source.device);
            if (!entry || entry->retired || entry->parked || entry->placeholder ||
                entry->trackId != source.track || !entry->runtimeIdentity) return;
            node = &devices_.nodeAt(entry->hostIndex);
            identity = entry->runtimeIdentity;
            output = source.point == ScopePoint::DeviceOutput;
        } else if (source.point == ScopePoint::ChainInput) {
            if (frozenSources_.contains(source.track)) {
                const auto cached = trackChain(source.track);
                if (!cached.empty()) node = cached.front();
            } else if (const auto gain = inputGains_.find(source.track); gain != inputGains_.end()) {
                node = gain->second.get();
            } else if (deviceLayout_) {
                // The first audio effect follows the last instrument. A rack's
                // stage is its sum, so tap its router before the branches.
                Node* first = nullptr;
                for (const auto* row : trackDevices(source.track, *deviceLayout_)) {
                    auto* stage = deviceStage(*row, *deviceLayout_);
                    if (!stage) continue;
                    if (stage->eventFlow() == EventFlow::Consume) first = nullptr;
                    else if (!first) first = stage;
                }
                if (first) {
                    node = first;
                    if (const auto rack = rackIds_.find(first); rack != rackIds_.end())
                        node = &racks_.at(rack->second)->router;
                }
            }
        }
        const auto nodeId = graph->find(*node);
        if (nodeId == kInvalidNode) return;
        const auto ports = node->scopePorts();
        // Port identity distinguishes a replaced Node under the same authored ID;
        // aliases such as ChainInput/first DeviceInput must share one writer. The
        // format epoch distinguishes newly prepared rates, precision and runtime.
        ScopeRuntime::PortKey key{ports.get(), output, runtimeEpoch_};
        auto& demand = desired[key];
        demand.ports = ports;
        demand.identity = std::move(identity);
        demand.seconds = (std::max)(demand.seconds, seconds);
        const auto arrival = static_cast<std::int64_t>(graph->arrivalOf(nodeId));
        const auto own = graph->outputLatencyOf(nodeId).value_or(arrival) - arrival;
        const auto latency = (spec_.delayCompensation ? arrival : 0) + (output ? own : 0);
        demand.latency = static_cast<std::int32_t>(std::clamp(latency,
            static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min()),
            static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())));
        resolved[source] = key;
    };
    for (const auto& [source, seconds] : scopeRuntime_->legacy) add(source, seconds);
    for (const auto& [id, request] : scopeRuntime_->requests) { (void)id; add(request.source, request.seconds); }

    std::map<ScopeRuntime::PortKey, ScopeRuntime::Binding> groups;
    std::map<ScopeSource, std::shared_ptr<ScopeTap>> bySource;
    auto plan = std::make_unique<ScopeRuntime::Bindings>();
    plan->items.reserve(desired.size());
    bool changed = desired.size() != scopeRuntime_->groups.size();
    for (const auto& [key, demand] : desired) {
        std::shared_ptr<ScopeTap> tap;
        const auto previous = scopeRuntime_->groups.find(key);
        const auto frames = std::ceil(spec_.sampleRate * demand.seconds);
        if (previous != scopeRuntime_->groups.end() &&
            previous->second.tap->sampleRate() == spec_.sampleRate &&
            static_cast<double>(previous->second.tap->capacity()) >= frames)
            tap = previous->second.tap;
        else { tap = std::make_shared<ScopeTap>(spec_.sampleRate, demand.seconds); changed = true; }
        tap->setLatency(demand.latency); // compatibility diagnostic; writes use Graph's cached values
        ScopeRuntime::Binding binding{key, demand.ports, demand.identity, tap};
        groups.emplace(key, binding);
        plan->items.push_back(std::move(binding));
    }
    for (const auto& [source, key] : resolved) bySource.emplace(source, groups.at(key).tap);
    // Acquire every potentially throwing lease lock before accepting a plan.
    // A requestScope rollback must not leave its failed request in a published
    // or deferred plan because a later lease-state lock failed.
    std::vector<std::unique_lock<std::mutex>> leaseLocks;
    leaseLocks.reserve(scopeRuntime_->requests.size());
    for (const auto& [id, request] : scopeRuntime_->requests) {
        (void)id;
        leaseLocks.emplace_back(request.state->mutex);
    }
    if (changed) scopeRuntime_->publishOrDefer(plan);
    scopeRuntime_->groups.swap(groups);
    scopeRuntime_->bySource.swap(bySource);
    for (const auto& [id, request] : scopeRuntime_->requests) {
        (void)id;
        const auto it = scopeRuntime_->bySource.find(request.source);
        request.state->current = it != scopeRuntime_->bySource.end() ? it->second : nullptr;
    }
    scopeRuntime_->dirty = false;
}

void Session::bindOwnerNodes() {
    HearingFlags hearingFlags;
    hearingFlags.soloInPlace = cueSettings_.soloInPlace;
    // Cue mode hides the stored Solo switches even when the render
    // has no live cue bus. Keep the clean Main mix in both sessions.
    hearingFlags.soloIsCue = cueSettings_.cueMode;
    hearingFlags.referenceTrack = cueSettings_.projectReferenceTrack;
    strips_.sync(model_, &transport_, stripAutomation_, spec_.delayCompensation, hearingFlags); // ADR-0163
    summing_.sync(model_);                                                                      // ADR-0174
    bindDeviceSources();                                                                        // ADR-0165
    cueMonitor_.configure(model_, cueSettings_, &transport_, stripAutomation_, spec_.performanceState);
}

void Session::bindDeviceSources() {
    deviceSourceProblems_.clear();
    placeholderAutomationProblems_.clear();
    std::set<std::int64_t> attached;
    for (Entry& e : entries_) {
        device::DeviceNode& node = devices_.nodeAt(e.hostIndex);
        DeviceAutomation* source = nullptr;
        if (!e.retired && deviceAutomation_) {
            const auto it = deviceAutomation_->byDevice.find(e.deviceId);
            if (it != deviceAutomation_->byDevice.end()) source = it->second.get();
        }
        // The binding itself is the keepAlive: the realiser keeps it with the
        // graph, so a retired graph never calls a freed source.
        node.setEventSource(source, source != nullptr ? std::shared_ptr<void>(deviceAutomation_)
                                                      : std::shared_ptr<void>{});
        if (source != nullptr) {
            attached.insert(e.deviceId);
            if (e.placeholder)
                placeholderAutomationProblems_.push_back("devices#" + std::to_string(e.deviceId) +
                                                ": a placeholder; its automation waits for the plug-in");
        }
    }
    if (deviceAutomation_)
        for (const auto& [id, source] : deviceAutomation_->byDevice)
            if (!attached.count(id))
                deviceSourceProblems_.push_back("devices#" + std::to_string(id) +
                                                ": has automation but is in no chain; not played");
}

bool Session::reenableAutomation() {
    if (overridden_.empty()) return true;
    overridden_.clear();
    return rebuild();
}

void Session::setAutomationWriteState(bool armed, bool recording) noexcept {
    automationArmed_ = armed;
    automationRecording_ = recording;
}

bool Session::hasAutomationLane(std::int64_t laneId) const {
    bool known = clipProject_ && clipGrooveAmountLane(*clipProject_) == laneId;
    if (stripAutomation_)
        for (const auto& [key, id] : stripAutomation_->laneFor) known = known || id == laneId;
    if (stripAutomation_)
        for (const auto& [key, id] : stripAutomation_->sendLaneFor) known = known || id == laneId;
    if (deviceAutomation_)
        for (const auto& [key, id] : deviceAutomation_->laneFor) known = known || id == laneId;
    return known;
}

bool Session::overrideAutomationLane(std::int64_t laneId) {
    if (overridden_.contains(laneId) || writingAutomation_.contains(laneId)) return true;
    if (!hasAutomationLane(laneId)) return false;
    overridden_.insert(laneId);
    return rebuild();
}

bool Session::beginAutomationWrite(std::int64_t laneId) {
    if (!loaded_ || !automationArmed_ || !automationRecording_) return false;
    if (writingAutomation_.contains(laneId)) return true;
    if (!hasAutomationLane(laneId)) return false;
    overridden_.erase(laneId);
    writingAutomation_.insert(laneId);
    return rebuild();
}

bool Session::applyLaunchedClipAutomationOverrides(bool rebuildOnChange) {
    if (!launchAudioDriver_) return false;
    const auto incarnation = launchIncarnation();
    if (incarnation != launchTrackIncarnation_) {
        launchTrackIncarnation_ = incarnation;
        lastSeenLaunchRun_.clear();
        launchOverflowPending_ = false;
    }
    std::array<LaunchedClip, 256> batch{};
    std::vector<std::pair<std::int64_t, std::int64_t>> launched;
    bool overflowed = false;
    for (int round = 0; round < 32; ++round) {
        bool batchOverflow = false;
        const auto count = launchAudioDriver_->drainLaunchedClips(batch, &batchOverflow);
        overflowed = overflowed || batchOverflow;
        if (incarnation != 0) {
            for (std::size_t i = 0; i < count; ++i) {
                if (batch[i].incarnation != incarnation || batch[i].clip == 0) continue;
                auto& seen = lastSeenLaunchRun_[batch[i].track];
                if (batch[i].run > seen) seen = batch[i].run;
                if (!overridden_.empty())
                    launched.emplace_back(batch[i].track, batch[i].clip);
            }
        }
        if (count < batch.size()) break;
        if (round == 31) overflowed = true;
    }
    if (overflowed && incarnation != 0) launchOverflowPending_ = true;
    if (launchOverflowPending_ && incarnation != 0) {
        std::vector<LaunchTrackStatus> tracks(kMaximumStoredLaunchTracks);
        LaunchStatusHeader status;
        if (readLaunchStatus(tracks, status) && status.incarnation == incarnation) {
            launchOverflowPending_ = false;
            for (std::size_t i = 0; i < status.trackCount; ++i) {
                if (tracks[i].clip == 0 || tracks[i].run == 0) continue;
                auto& seen = lastSeenLaunchRun_[tracks[i].track];
                if (tracks[i].run > seen) {
                    seen = tracks[i].run;
                    if (!overridden_.empty())
                        launched.emplace_back(tracks[i].track, tracks[i].clip);
                }
            }
        }
    }
    if (overridden_.empty() || launched.empty()) return false;
    std::sort(launched.begin(), launched.end());
    launched.erase(std::unique(launched.begin(), launched.end()), launched.end());
    const auto laneTrack = [this](const rows::AutomationLane& row) -> std::optional<std::int64_t> {
        if (row.ownerKind == "track") return row.ownerId;
        if (row.ownerKind == "routing") {
            const auto route = std::find_if(model_.routing.begin(), model_.routing.end(),
                [&](const rows::Routing& candidate) { return candidate.id == row.ownerId; });
            if (route != model_.routing.end() && route->kind == "send" && route->srcKind == "track")
                return route->srcId;
            return std::nullopt;
        }
        if (row.ownerKind != "device") return std::nullopt;
        std::set<std::int64_t> visited;
        std::int64_t deviceId = row.ownerId;
        while (visited.insert(deviceId).second) {
            const auto dev = std::find_if(model_.devices.begin(), model_.devices.end(),
                [&](const rows::Device& candidate) { return candidate.id == deviceId; });
            if (dev == model_.devices.end()) return std::nullopt;
            const auto chain = std::find_if(model_.deviceChains.begin(), model_.deviceChains.end(),
                [&](const rows::DeviceChain& candidate) { return candidate.id == dev->chainId; });
            if (chain == model_.deviceChains.end()) return std::nullopt;
            if (chain->trackId) return chain->trackId;
            if (!chain->parentDeviceId) return std::nullopt;
            deviceId = *chain->parentDeviceId;
        }
        return std::nullopt;
    };
    bool cleared = false;
    for (const auto& [trackId, clipId] : launched) {
        const auto slotClip = std::find_if(model_.slotClips.begin(), model_.slotClips.end(),
            [&](const rows::Clip& candidate) {
                return candidate.id == clipId && candidate.trackId == trackId && !candidate.muted;
            });
        if (slotClip == model_.slotClips.end()) continue;
        for (const auto& data : model_.automationData) {
            if (!data.clipId || *data.clipId != clipId || !overridden_.contains(data.laneId)) continue;
            const auto lane = std::find_if(model_.automationLanes.begin(), model_.automationLanes.end(),
                [&](const rows::AutomationLane& candidate) { return candidate.id == data.laneId && candidate.enabled; });
            if (lane == model_.automationLanes.end()) continue;
            const auto ownerTrack = laneTrack(*lane);
            if (!ownerTrack || *ownerTrack != trackId) continue;
            const StreamReader<AutomationPoint> reader(data.blob, FourCC::Automation);
            if (!reader.ok() || reader.count() == 0) continue;
            if (overridden_.erase(data.laneId) != 0) cleared = true;
        }
    }
    if (cleared && rebuildOnChange) (void)rebuild();
    return cleared;
}

bool Session::finishAutomationWrite(std::int64_t laneId, bool follow) {
    if (writingAutomation_.erase(laneId) == 0) return false;
    (void)applyLaunchedClipAutomationOverrides(false);
    if (!follow) overridden_.insert(laneId);
    return rebuild();
}

bool Session::reenableAutomation(std::int64_t laneId) {
    if (overridden_.erase(laneId) == 0) return false;
    return rebuild();
}

bool Session::deviceActivatorAvailable(std::int64_t deviceId) const noexcept {
    return resolvedAutomationDevice(deviceId, model_, true) != nullptr;
}

std::optional<bool> Session::deviceActivatorPlaying(std::int64_t deviceId) const noexcept {
    if (!deviceAutomation_) return std::nullopt;
    const auto source = deviceAutomation_->byDevice.find(deviceId);
    return source == deviceAutomation_->byDevice.end() ? std::nullopt : source->second->playingEnabled();
}

bool Session::overrideDeviceActivator(std::int64_t deviceId) {
    if (!deviceAutomation_ || !deviceActivatorAvailable(deviceId)) return true;
    const bool cleared = applyLaunchedClipAutomationOverrides(false);
    const auto lane = deviceAutomation_->laneFor.find({deviceId, std::string(kDeviceActivatorParamRef)});
    if (lane == deviceAutomation_->laneFor.end() || overridden_.contains(lane->second) ||
        writingAutomation_.contains(lane->second)) return cleared ? rebuild() : true;
    overridden_.insert(lane->second);
    return rebuild();
}

bool Session::overrideDeviceAutomation(std::int64_t deviceId, const std::string& paramId) {
    if (!deviceAutomation_) return true;
    const auto* instance = instanceFor(deviceId);
    if (knownNonAutomatable(instance,paramId,false)) return true;
    const auto ref = automationParamRef(instance ? instance->identity().format : "",paramId);
    if (!ref || *ref == kDeviceActivatorParamRef) return true;
    const bool cleared = applyLaunchedClipAutomationOverrides(false);
    const auto lane = deviceAutomation_->laneFor.find({deviceId,*ref});
    if (lane == deviceAutomation_->laneFor.end() || overridden_.contains(lane->second) ||
        writingAutomation_.contains(lane->second)) return cleared ? rebuild() : true;
    overridden_.insert(lane->second);
    return rebuild();
}

bool Session::tick(std::int64_t nowMs) {
    retryReaderSwap();
    // Retire a completed, stopped-pending, or late-returned scene on the owner, never in the callback.
    const bool stoppedPending = sceneClockPending() &&
        launchAudioDriver_->stoppedPreparedSceneToken() >= preparedScene_->token &&
        !playbackRunning_.load(std::memory_order_acquire);
    const bool retireLateBack = retireSceneClockAfterToken_ != 0 && hasPerformedSceneClock() &&
        launchAudioDriver_ && launchAudioDriver_->performedSceneToken() >= retireSceneClockAfterToken_;
    if ((hasPerformedSceneClock() && (!playbackRunning_.load(std::memory_order_acquire) ||
                                     returnedClockDiscontinuous())) || stoppedPending || retireLateBack) {
        if (const auto* store = adi::detail::appliedSourceStore(appliedSource_))
            (void)restoreArrangementClock(*store, {}, retireLateBack);
    }
    if (!presentationPending_) collectScopeTaps();
    if (launchAudioDriver_) launchAudioDriver_->collectSourceEdit();
    (void)applyLaunchedClipAutomationOverrides(true);
    if(gestureAudio_)gestureAudio_->collect();
    if(auto* playback=clips())playback->collectPitchComparisons();
    mainLoudness_.collect();
    cueMonitor_.collect();
    const auto clients=runtimeClients_;
    for(const auto& client:clients)client->pump(nowMs);
    std::erase_if(runtimeClients_,[](const auto& client){return client->releasable();});
    pumpGestureCoordinator(*this,nowMs);
    if (auto* playback = clips(); playback && playback->pollDecodeProblems())
        refreshProblems();
    const auto failures = devices_.stats().rebuildsFailed;
    const bool retapped = devices_.tick(nowMs);
    // A retap request can precede adoption by several callbacks. Compare
    // against the active plan even on ticks that saw no device report.
    const Graph* current = graph_.currentGraph();
    const auto sequence = current ? current->appliedLatencySequence() : 0;
    const bool retry = presentationPending_;
    if (retry || graph_.currentGeneration() != presentedGeneration_ ||
        ((sequence & 1u) == 0 && sequence != presentedLatencySequence_)) {
        syncGraphPresentation();
        if (retry && !presentationPending_) error_.clear();
    } else if (devices_.stats().rebuildsFailed != failures) {
        try { refreshProblems(); }
        catch (const std::exception&) { presentationPending_ = true; }
    }
    return retapped;
}

// ---------------------------------------------------------------------------
// BlockProcessor
// ---------------------------------------------------------------------------

void Session::prepare(double sampleRate, std::int32_t maxFrames) {
    prepareFormat(sampleRate, maxFrames, false);
}

void Session::prepareWithGraphWorkers(double sampleRate, std::int32_t maxFrames,
                                     std::uint32_t workers, std::int32_t minimumFrames) {
    if (!supportedDeviceRate(sampleRate) || !supportedDeviceBuffer(maxFrames)) {
        prepare(sampleRate, maxFrames);
        return;
    }
    constexpr std::uint32_t minimumNodes = 2;
    const auto revision = graph_.configurationRevision();
    const bool configured = graph_.setParallelRendering(workers, minimumFrames, minimumNodes);
    if (prepareFormat(sampleRate, maxFrames, graph_.configurationRevision() != revision))
        return;
    if (configured && workers != 0) {
        // A failed parallel preparation must still give the device a chance to play serially.
        graph_.setParallelRendering(0, minimumFrames, minimumNodes);
        (void)prepareFormat(sampleRate, maxFrames, true);
    }
}

bool Session::prepareFormat(double sampleRate, std::int32_t maxFrames, bool workerPolicyChanged) {
    ++stats_.prepares;
    const bool changed = (sampleRate != spec_.sampleRate) || (maxFrames != spec_.maxFrames);
    if (changed) {
        recording_->stop();
        midiInputCapture_->deviceStopped();
        resetMidiInput();
        clearMidiPreviewDevice();
        if (transport_.countInRemaining() > 0)
            transport_.play(false);
        countInTail_ = false;
        clickCaptureEdgeCount_ = 0;
        clickEnvelope_ = 0;
        clickWasPlaying_ = false;
    }

    // Decision 3, second half: same format, graph live, nothing to do. A driver
    // that stops and restarts at the same size -- a device-list change, a
    // sleep/wake -- must not produce a seam the user did not ask for.
    if (!changed && !workerPolicyChanged && live_ && formatPlayable_) return true;

    if (!supportedDeviceRate(sampleRate) || !supportedDeviceBuffer(maxFrames)) {
        error_ = "Audio playback needs an integer rate of 44.1 to 768 kHz and a buffer of 1 to 4096 samples.";
        live_ = false;
        formatPlayable_ = false;
        driverFormatMatchesSpec_ = false;
        return false;
    }
    const auto previousSpec = spec_;
    const auto previousTransport = transport_;
    if (changed) {
        ++runtimeEpoch_;
        ++stats_.formatChanges;
        // SC-382: the song stays where it was. The position is kept in samples, so a new rate moved it
        // (4.01 s became 1.85 s from 44.1 to 96 kHz); it is carried over as time. Loops follow from their
        // ticks at the rebuild.
        if (sampleRate != spec_.sampleRate && spec_.sampleRate > 0 && sampleRate > 0) {
            const auto oldPosition = transport_.position();
            const auto remaining = transport_.playbackRemaining();
            const auto scaleSample = [&](std::int64_t sample) {
                const auto seconds = static_cast<long double>(sample) / spec_.sampleRate;
                return static_cast<std::int64_t>(std::llround(seconds * sampleRate));
            };
            transport_.locate(scaleSample(oldPosition)); // playing or not, as it was
            if (remaining > 0) {
                const auto end = scaleSample(oldPosition + remaining);
                if (end > transport_.position())
                    transport_.setPlaybackEnd(end);
                else
                    transport_.play(false); // the last fraction of a sample rounded onto the end
            }
        }
        spec_.sampleRate = sampleRate;
        spec_.maxFrames = maxFrames;
        live_ = false;
    }
    formatPlayable_ = !loaded_ || rebuild(); // silent until a project arrives
    driverFormatMatchesSpec_ = formatPlayable_ || !changed;
    if (!formatPlayable_) {
        spec_ = previousSpec;
        transport_ = previousTransport;
        live_ = false;
    }
    return formatPlayable_;
}

bool Session::setParallelRendering(std::uint32_t workers,std::int32_t minimumFrames,std::uint32_t minimumNodes,RenderWorkers::Initializer initialize,void* context) {
    if(!graph_.setParallelRendering(workers,minimumFrames,minimumNodes,initialize,context))return false;
    if(!loaded_)return true;
    return rebuild();
}

bool Session::setPrecision(Precision p) {
    if (p == spec_.precision) return true;
    // A format change of its own: every buffer, sum and ring changes width,
    // so it is a new graph, never a change to the playing one (ADR-0207 d2).
    const Precision previous = spec_.precision;
    const auto previousChanges = stats_.formatChanges;
    const auto previousEpoch = runtimeEpoch_;
    ++stats_.formatChanges;
    ++runtimeEpoch_;
    spec_.precision = p;
    graph_.setPrecision(p);
    if (!loaded_) return true;
    if (rebuild()) return true;
    stats_.formatChanges = previousChanges;
    runtimeEpoch_ = previousEpoch;
    spec_.precision = previous;
    graph_.setPrecision(previous);
    // A failed preparation may already have handed the new precision
    // to shared nodes. Re-prepare the old format and its Cancel graph
    // before another fixed-format edit can use those nodes.
    auto reason = std::move(error_);
    const auto restored = rebuildGestureRuntime(gestureRuntime_, true);
    if (!(restored ? *restored : rebuild()))
        reason += ". Restoring the previous precision failed: " + error_;
    error_ = std::move(reason);
    return false;
}

bool Session::setDelayCompensation(bool on) {
    if(on==spec_.delayCompensation)return true;
    const bool previous=spec_.delayCompensation;
    spec_.delayCompensation=on;graph_.setDelayCompensation(on);
    if(!loaded_)return true;
    if(rebuild())return true;
    spec_.delayCompensation=previous;graph_.setDelayCompensation(previous);
    // Returning the setting to its old value still advances the host
    // configuration. A drag must be able to cancel under that revision.
    auto reason = std::move(error_);
    if (const auto restored = rebuildGestureRuntime(gestureRuntime_); restored && !*restored)
        reason += ". Restoring delay compensation failed: " + error_;
    error_ = std::move(reason);
    return false;
}

TransportInfo Session::TimingView::at(const Transport& transport) const noexcept {
    TransportInfo info;
    info.stripLanes = stripLanes.get();
    info.scales = scales ? &*scales : nullptr;
    info.playing = transport.playing();
    info.transportRevision = transport.revision();
    info.timelineSample = transport.sampleAt(0);
    const auto projection = renderClock();
    const auto ticks = projection.tickAt(info.timelineSample);
    info.bpm = projection.bpmAt(ticks);
    constexpr auto ppq = textproj::kPPQ; // SPEC 4.2; exact as Pd float
    constexpr auto whole = textproj::kWhole;
    info.ticksInQuarter = ticks % ppq;
    if (const auto* point = projection.atSample(info.timelineSample); point && point->meter) {
        const auto& meter = *point->meter;
        info.timeSigNumerator = static_cast<int>(meter.numerator);
        info.timeSigDenominator = static_cast<int>(meter.denominator);
        const auto beatTicks = whole / meter.denominator;
        const auto beats = (ticks - meter.posTicks) / beatTicks;
        info.bar = point->bar + beats / meter.numerator + 1;
        info.beat = beats % meter.numerator + 1;
        return info;
    }

    // Default 4/4 from zero. A change truncating a bar still counts that bar.
    // Driver traversal avoids MSVC Debug's locking vector iterators.
    std::int64_t start = 0, barsBefore = 0;
    std::int64_t barTicks = whole;
    for (std::size_t i = 0; i < signatures.size(); ++i) {
        const auto& meter = signatures[i];
        if (meter.posTicks > ticks) break;
        if (meter.posTicks < start || meter.numerator <= 0 || meter.numerator > 255 ||
            meter.denominator <= 0 || meter.denominator > 128 || (whole % meter.denominator) != 0)
            continue;
        const auto span = meter.posTicks - start;
        barsBefore += span / barTicks + (span % barTicks != 0 ? 1 : 0);
        start = meter.posTicks;
        info.timeSigNumerator = static_cast<int>(meter.numerator);
        info.timeSigDenominator = static_cast<int>(meter.denominator);
        barTicks = whole * meter.numerator / meter.denominator;
    }
    const auto into = ticks - start;
    const auto beatTicks = std::max<std::int64_t>(1, whole / info.timeSigDenominator);
    info.bar = barsBefore + into / barTicks + 1;
    info.beat = (into % barTicks) / beatTicks + 1;
    return info;
}

std::int64_t Session::TimingView::sampleForTick(std::int64_t tick) const noexcept {
    const long double sample = static_cast<long double>(tempo.ticksToSeconds(tick)) * sampleRate;
    constexpr auto limit = std::numeric_limits<std::int64_t>::max();
    if (!std::isfinite(sample) || sample >= static_cast<long double>(limit)) return limit;
    if (sample <= 0) return 0;
    return static_cast<std::int64_t>(std::llround(sample));
}

ScenePlaybackClock Session::TimingView::renderClock() const noexcept {
    return {tempo, followClock ? followClock->cuts() : std::span<const SceneFollowClock::Point>{}, sampleRate};
}

std::span<const rows::TimeSignature> Session::TimingView::metersAt(std::int64_t sample) const noexcept {
    const auto* cut = renderClock().atSample(sample);
    if (cut && cut->meter) return {&*cut->meter, 1};
    return signatures;
}

void Session::TimingView::performFollow(LaunchSceneTransition& edge) const noexcept {
    const auto* clock = launchAudio->sceneClock(edge.scene);
    if (clock && !outerTempo) edge.tempoBpm = clock->bpm.value_or(0);
    if (clock && clock->signature) {
        edge.signatureNumerator = static_cast<std::int32_t>(clock->signature->numerator);
        edge.signatureDenominator = static_cast<std::int32_t>(clock->signature->denominator);
    }
    if (edge.tempoBpm > 0 || edge.signatureNumerator > 0) {
        auto cut = renderClock().change(edge, false);
        if (edge.signatureNumerator > 0) {
            const auto before = deviceAt(edge.sample);
            cut.bar = before.bar + (static_cast<double>(edge.tick) / ScenePlaybackClock::ppq > before.barStart ? 1 : 0);
        }
        followClock->add(cut);
    }
    if (session->publishedSceneGeneration_.load(std::memory_order_acquire) > gestureGeneration) {
        // The callback pinned the outgoing graph before this edit arrived.
        // Keep the launch, then reconcile its clock on adoption, once.
        followClock->late = edge;
        followClock->lateGeneration = gestureGeneration;
    }
}

bool Session::TimingView::beginFollowBlock(std::int32_t frames, LaunchSceneTransition& edge) const noexcept {
    const auto& transport = session->transport_;
    const auto sample = transport.sampleAt(0);
    followClock->begin(sample, transport.playing(), transport.revision(), frames);
    if (!followClock->late || gestureGeneration == followClock->lateGeneration) return false;
    const auto pending = *followClock->late;
    followClock->late.reset();
    const auto* clock = launchAudio->sceneClock(pending.scene);
    if (!clock || ((outerTempo || clock->bpm.value_or(0) == pending.tempoBpm) &&
        (!clock->signature || (clock->signature->numerator == pending.signatureNumerator &&
                               clock->signature->denominator == pending.signatureDenominator)))) return false;
    edge = {pending.scene, sample, renderClock().tickAt(sample), 0, pending.ordinal, true};
    edge.clockOnly = true;
    performFollow(edge);
    return true;
}

LaunchBlock Session::TimingView::launchBlock(std::int32_t frames) const noexcept {
    LaunchBlock block;
    block.frames = frames;
    block.global = settings.launchQuantization.value_or(launchAudio->globalQuantization());
    block.meters = metersAt(session->transport_.sampleAt(0));
    block.sceneGeneration = gestureGeneration;
    block.followClock = [](const void* state, LaunchSceneTransition& edge,
                           std::span<const rows::TimeSignature>& meters) noexcept {
        const auto& timing = *static_cast<const TimingView*>(state);
        timing.performFollow(edge);
        meters = timing.metersAt(edge.sample);
    };
    block.warpClock = [](const void* state, std::int64_t sample, LaunchWarpPosition& position) noexcept {
        const auto& timing = *static_cast<const TimingView*>(state);
        const auto* cut = timing.renderClock().atSample(sample);
        if (!cut || cut->bpm <= 0) return;
        position.framesPerTick = timing.sampleRate * 60. / (cut->bpm * ScenePlaybackClock::ppq);
        position.anchorFrame = cut->seconds * timing.sampleRate +
            (static_cast<double>(position.anchorTick) - static_cast<double>(cut->tick)) * position.framesPerTick;
    };
    block.returnClock = [](const void* state, std::int64_t sample) noexcept {
        const auto& timing = *static_cast<const TimingView*>(state);
        if (!timing.followClock) return;
        timing.followClock->late.reset();
        const auto projection = timing.renderClock();
        const auto* active = projection.atSample(sample);
        if (!active || (active->bpm <= 0 && !active->meter)) return;
        LaunchSceneTransition edge{};
        edge.sample = sample;
        edge.tick = projection.tickAt(sample);
        timing.followClock->add(projection.change(edge, true));
        timing.clockReturn = ClockReturn{edge.sample, edge.tick};
    };
    if (!followClock) {
        block.followClock = nullptr;
        block.returnClock = nullptr;
        block.warpClock = nullptr;
    }
    block.followActionsEnabled = settings.followActionsEnabled;
    block.preparedScenePinned = true;
    if (preparedScene) block.preparedScene = *preparedScene;
    block.sampleRate = sampleRate;
    block.preciseTickAtSample = [](const void* state, std::int64_t sample) noexcept {
        return static_cast<const TimingView*>(state)->quartersAt(sample) * static_cast<double>(textproj::kPPQ);
    };
    block.notePositionAtSample = [](const void* state, std::int64_t sample) noexcept {
        const auto& timing = *static_cast<const TimingView*>(state);
        return timing.renderClock().position(sample);
    };
    block.clock = this;
    block.tickAtSample = [](const void* state, std::int64_t sample) noexcept {
        const auto& timing = *static_cast<const TimingView*>(state);
        return timing.renderClock().tickAt(sample);
    };
    block.sampleAtTick = [](const void* state, std::int64_t tick) noexcept {
        return static_cast<const TimingView*>(state)->renderClock().sampleAt(tick);
    };
    return block;
}

void Session::TimingView::setBraceSamples(std::int64_t begin, std::int64_t end) noexcept {
    loopBegin = begin;
    punchOutSample = end;
    // A sub-sample loop plays one frame. Linear capture uses the original boundary.
    loopEnd = end <= begin && begin < std::numeric_limits<std::int64_t>::max() ? begin + 1 : end;
}

void Session::TimingView::prepareDeviceClockChanges() {
    lastTickSeconds = tempo.ticksToSeconds(std::numeric_limits<std::int64_t>::max());
    deviceClockChanges.clear();
    deviceClockChanges.reserve(tempo.events.size() + signatures.size());
    const auto add = [&](std::int64_t tick) {
        deviceClockChanges.emplace_back(sampleForTick(tick), tick);
    };
    for (const auto& event : tempo.events) add(event.posTicks);
    for (const auto& meter : signatures) add(meter.posTicks);
    std::sort(deviceClockChanges.begin(), deviceClockChanges.end());
}

double Session::TimingView::quartersAt(std::int64_t sample) const noexcept {
    const double seconds = static_cast<double>(sample) / sampleRate;
    if (sample <= 0)
        return seconds * tempo.bpmAt(0) / 60.0;
    constexpr auto maximumTick = std::numeric_limits<std::int64_t>::max();
    constexpr double ppq = static_cast<double>(textproj::kPPQ);
    if (seconds >= lastTickSeconds)
        return static_cast<double>(maximumTick) / ppq;
    const auto pos = renderClock().position(sample);
    return (static_cast<double>(pos.wholeTick) + pos.fraction) / ppq;
}

DeviceTransport Session::TimingView::deviceAt(std::int64_t sample) const noexcept {
    constexpr double ppq = static_cast<double>(textproj::kPPQ);
    DeviceTransport result;
    result.sample = sample;
    result.quarterNotes = quartersAt(sample);
    const auto* changes = deviceClockChanges.data();
    const auto* endOfChanges = changes + deviceClockChanges.size();
    const auto* next = std::upper_bound(changes, endOfChanges, sample,
        [](std::int64_t value, const auto& change) { return value < change.first; });
    if (next != endOfChanges) result.nextChange = next->first;
    constexpr auto maximumTick = std::numeric_limits<std::int64_t>::max();
    const auto seconds = static_cast<double>(sample) / sampleRate;
    const auto projection = renderClock();
    auto tick = seconds >= lastTickSeconds ? maximumTick : projection.tickAt(sample);
    const auto* point = projection.atSample(sample);
    if (!projection.cuts.empty()) {
        const auto* after = point ? point + 1 : projection.cuts.data();
        if (after != projection.cuts.data() + projection.cuts.size())
            result.nextChange = std::min(result.nextChange, after->sample);
    }
    if (point) {
        result.quarterNotes = std::max(result.quarterNotes, static_cast<double>(point->tick) / ppq);
    } else if (next != changes) {
        const auto changeTick = (next - 1)->second;
        tick = std::max(tick, changeTick);
        result.quarterNotes = std::max(result.quarterNotes, static_cast<double>(changeTick) / ppq);
    }
    result.bpm = projection.bpmAt(tick);
    const auto& transport = session->transport_;
    result.playing = transport.playing();
    result.recording = result.playing && session->recordingForDevices_.load(std::memory_order_acquire);
    result.looping = transport.looping();
    if (result.looping) {
        result.loopBegin = transport.loopBegin();
        result.loopEnd = transport.loopEnd();
        result.loopBeginQuarterNotes = quartersAt(result.loopBegin);
        result.loopEndQuarterNotes = quartersAt(result.loopEnd);
    }

    std::int64_t start = 0;
    std::int64_t barsBefore = 0;
    std::int64_t barTicks = textproj::kWhole;
    for (std::size_t i = 0; i < signatures.size(); ++i) {
        const auto& meter = signatures[i];
        if (meter.posTicks > tick) break;
        if (meter.posTicks < start || meter.numerator <= 0 || meter.numerator > 255 ||
            meter.denominator <= 0 || meter.denominator > 128 || (textproj::kWhole % meter.denominator) != 0)
            continue;
        const auto span = meter.posTicks - start;
        barsBefore += span / barTicks + (span % barTicks != 0 ? 1 : 0);
        start = meter.posTicks;
        result.numerator = static_cast<int>(meter.numerator);
        result.denominator = static_cast<int>(meter.denominator);
        barTicks = textproj::kWhole * meter.numerator / meter.denominator;
    }
    if (point && point->meter) {
        start = point->meter->posTicks;
        barsBefore = point->bar;
        result.numerator = static_cast<int>(point->meter->numerator);
        result.denominator = static_cast<int>(point->meter->denominator);
        barTicks = textproj::kWhole * result.numerator / result.denominator;
    }
    const double startQuarters = static_cast<double>(start) / ppq;
    const double barQuarters = static_cast<double>(barTicks) / ppq;
    const auto barsIntoMeter = sample < 0
        ? static_cast<std::int64_t>(std::floor(result.quarterNotes / barQuarters))
        : (tick - start) / barTicks;
    result.bar = barsBefore + barsIntoMeter;
    result.barStart = startQuarters + static_cast<double>(barsIntoMeter) * barQuarters;
    return result;
}

bool Session::TimingView::projectLoop(Transport& transport) const noexcept {
    const bool sameLoop = session->loopApplied_ && session->loopOn_ == settings.loopEnabled &&
                          session->loopStartTick_ == settings.loopStartTicks && session->loopEndTick_ == settings.loopEndTicks;
    if (!settings.hasLoop || (sameLoop && session->loopBegin_==loopBegin && session->loopEnd_==loopEnd)) return false;
    if (sameLoop) transport.retimeLoop(loopBegin,loopEnd,settings.loopEnabled);
    else transport.editLoop(loopBegin,loopEnd,settings.loopEnabled); // SC-685: playing, the position stays
    return true;
}

void Session::TimingView::applyLoop() const noexcept {
    if (!projectLoop(session->transport_)) return;
    session->loopApplied_=true;session->loopOn_=settings.loopEnabled;session->loopBegin_=loopBegin;session->loopEnd_=loopEnd;
    session->loopStartTick_ = settings.loopStartTicks; session->loopEndTick_ = settings.loopEndTicks;
}

void Session::prepareSourceReadiness(TimingView& timing, const ClipPlayback& clips) {
    timing.sourceReadiness = clips.readiness();
    const auto* previous = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    // Use the publication's unique owner-assigned generation for each changed
    // tempo. Equal clocks carry the same revision through superseding edits.
    timing.tempoRevision = previous && previous->tempo.events == timing.tempo.events
        ? previous->tempoRevision : timing.gestureGeneration;
    timing.authoredPerformanceTempo = timing.spec.performanceState && !timing.spec.offline &&
        !timing.spec.exporting && !primeExternalAt_ && !timing.spec.externalTempoBpm && performedTempo_.empty();
    if (timing.authoredPerformanceTempo)
        timing.delayedSourceReadiness = clips.readiness(ClipPlayback::ReadinessScope::Delayed);
}

bool Session::TimingView::samePausedTempo(const TimingView& previous) const noexcept {
    if (previous.tempoRevision == tempoRevision) return true;
    if (comparedPausedTempo != previous.tempoRevision) {
        const auto& left = previous.tempo.events;
        const auto& right = tempo.events;
        matchesComparedPausedTempo = left.size() == right.size() &&
            (left.empty() || std::equal(left.data(),left.data() + left.size(),right.data()));
        comparedPausedTempo = previous.tempoRevision;
    }
    return matchesComparedPausedTempo;
}

void Session::TimingView::collectRetiredSources() const noexcept {
    if (auto* driver = session->launchAudioDriver_.get()) driver->collectPinnedSourceOwners();
}

bool Session::TimingView::readyToAdopt(const GraphTransportState* before) const noexcept {
    const auto* previous = dynamic_cast<const TimingView*>(before);
    if (!previous || previous->session != session) return true;
    const auto playing = session->transport_.playing();
    // A queued read for the previous transport position cannot establish
    // readiness after a jump. Ordinary edits still wait on the active reader.
    const bool relocated = playing && primedPlaying && session->transport_.revision() != primedRevision;
    if (!relocated && readerSwap && readerSwap->awaitingPrime()) return false;
    const auto oldPosition = session->transport_.position();
    // Only the driver can move its transport. Use the last graph actually
    // heard, even if the owner published several tempo edits in one block.
    const bool retiring = previous->hasSceneTempo && authoredPerformanceTempo &&
                          previous->tempoRevision != tempoRevision && previous->sampleRate == sampleRate;
    const auto projectSample = [&](std::int64_t sample) noexcept {
        return sampleForTick(previous->tempo.secondsToTicks(static_cast<double>(sample) / previous->sampleRate));
    };
    const auto position = retiring ? projectSample(oldPosition) : oldPosition;
    const auto projectPosition = [&](Transport& transport) noexcept {
        if (!retiring) return;
        const auto remaining = transport.playbackRemaining();
        if (oldPosition != position) {
            transport.locate(position);
            if (remaining > 0) transport.setPlaybackEnd(projectSample(oldPosition + remaining));
        }
        if (!settings.hasLoop && transport.loopEnd() > transport.loopBegin())
            transport.retimeLoop(projectSample(transport.loopBegin()), projectSample(transport.loopEnd()), transport.looping());
    };
    const auto protectExternal = playing && protectExternalSessionAudio;
    // Compare with the graph that actually played. The owner's prior publication
    // can have been superseded before its page reader ever reached the driver.
    // A global pause preserves the old slot run on the same clock.
    const bool compatibleFormat = previous->sampleRate == sampleRate && previous->spec.channels == spec.channels &&
        previous->spec.maxFrames == spec.maxFrames;
    const bool protectPinned = (protectExternal || protectCompatiblePinnedPages) && compatibleFormat;
    auto* driver = session->launchAudioDriver_.get();
    const bool dropped = (protectExternal || protectPinned) && previous->launchAudio && driver &&
        driver->dropsRunningProtectedAudio(*previous->launchAudio,launchAudio.get(),
            position,protectExternal,protectPinned);
    if (dropped && (playing || preparedPinnedRestart || samePausedTempo(*previous))) return false;
    // The playhead may have moved since the owner's last prime. Ask the
    // worker for the actual next block before relinquishing the old graph,
    // unless an explicit Locate/Play jump invalidated the pre-jump prime.
    if (playing && checkReplacement && !relocated && compatibleFormat && previous->spec.precision == spec.precision) {
        auto requested = session->transport_;
        projectPosition(requested);
        (void)projectLoop(requested);
        if (!sourceReadiness(requested, spec.maxFrames, true)) return false;
    }
    if (playing && delayedSourceReadiness && previous->authoredPerformanceTempo &&
        previous->tempoRevision != tempoRevision && compatibleFormat &&
        previous->spec.precision == spec.precision && previous->spec.delayCompensation == spec.delayCompensation) {
        // The driver owns this clock. Its elapsed and loop history select the
        // page that will actually be heard after this generation's source delay.
        auto requested = session->transport_;
        (void)projectLoop(requested);
        if (!delayedSourceReadiness(requested,spec.maxFrames,true)) return false;
    }
    projectPosition(session->transport_);
    if (driver) {
        driver->discardIncompatiblePinnedRuns(compatibleFormat ? launchAudio.get() : nullptr,position);
        if (dropped && launchAudio) driver->retainPinnedRuns(*previous->launchAudio,*launchAudio,position);
    }
    return true;
}

const TransportInfo* Session::TimingView::beginBlock()const noexcept {
    if(generationControls)generationControls->apply();
    const StripLaneBindings* overlay=gestureAudio?gestureAudio->apply(gestureGeneration):nullptr;
    applyLoop();
    blockInfo=at(session->transport_);
    blockInfo.deviceClock = &session->transport_;
    blockInfo.deviceClockContext = this;
    blockInfo.devicePosition = [](const void* context, std::int64_t sample) noexcept {
        return static_cast<const TimingView*>(context)->deviceAt(sample);
    };
    if(overlay)blockInfo.stripLanes=overlay;
    return &blockInfo;
}

void Session::publishDriverClock() noexcept {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(std::atomic<std::int64_t>::is_always_lock_free);
    static_assert(std::atomic<double>::is_always_lock_free);
    static_assert(std::atomic<bool>::is_always_lock_free);
    // All fields and the sequence use one sequentially-consistent order. This
    // is a bounded atomic snapshot, never an audio-side lock or retry loop.
    driverClockSequence_.fetch_add(1);
    driverSample_.store(transport_.position());
    driverStreamed_.store(transport_.streamedFrames());
    driverLoopBegin_.store(transport_.looping() ? transport_.loopBegin() : 0);
    driverLoopEnd_.store(transport_.looping() ? transport_.loopEnd() : 0);
    driverRevision_.store(transport_.revision());
    // prepareFormat relocates transport in the device clock. A graph can
    // still carry the previous rate during an active gesture. The format
    // changes only with the driver quiescent, like the transport relocation.
    driverSampleRate_.store(spec_.sampleRate);
    driverPlaying_.store(transport_.playing());
    driverSelectionPlayback_.store(transport_.playbackRemaining() > 0);
    driverClockSequence_.fetch_add(1);
}
bool Session::readDriverClock(DriverClock& result) const noexcept {
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        const auto before = driverClockSequence_.load();
        if ((before & 1U) != 0) continue;
        DriverClock candidate;
        candidate.sample = driverSample_.load();
        candidate.streamedFrames = driverStreamed_.load();
        candidate.loopBegin = driverLoopBegin_.load();
        candidate.loopEnd = driverLoopEnd_.load();
        candidate.revision = driverRevision_.load();
        candidate.sampleRate = driverSampleRate_.load();
        candidate.playing = driverPlaying_.load();
        candidate.selectionPlayback = driverSelectionPlayback_.load();
        if (driverClockSequence_.load() == before) { result = candidate; return true; }
    }
    return false;
}
// Live: an edit committed during playback never interrupts it (walk-A A21). Every new
// generation's readers start cold, so while the driver plays, read the pages at its
// playhead (and the loop head) before the graph is published; priming waits for the
// two pages of look-ahead too. On timeout the driver keeps the previous
// generation while the owner retries the latest replacement on tick.
// Stopped, the pages at the playhead are read too, where Play starts (walk-B B12): Space
// commits `transport.play` before it posts Play, and the generation that commit builds
// while stopped could be published just after the driver started, cold, so the second
// block of playback was silent. Only while a driver runs: with no device nothing plays.
// An unfinished Warp render must not hold the owner here. Start its worker
// and prime ordinary sources as before, then check the complete replacement.
void Session::primeWhilePlaying(const std::shared_ptr<ClipPlayback>& clips, TimingView& timing) {
    using namespace std::chrono_literals;
    if (driverClockSequence_.load() == 0) return;
    const auto* previous = dynamic_cast<const TimingView*>(graph_.adoptedTransportState());
    timing.checkReplacement = previous && previous->session == this && previous->sampleRate == timing.sampleRate &&
        previous->spec.channels == timing.spec.channels && previous->spec.maxFrames == timing.spec.maxFrames &&
        previous->spec.precision == timing.spec.precision && !timing.spec.offline && !timing.spec.exporting &&
        !timing.spec.synchronousClipReads;
    DriverClock clock;
    if (readDriverClock(clock)) {
        timing.primedPlaying = clock.playing;
        timing.primedRevision = clock.revision;
        const bool primed = primePlayingPages(*clips, timing, clock, 100ms, false);
        if (!clock.playing || !timing.checkReplacement ||
            (primed && primePlayingPages(*clips, timing, clock, 0ms, true))) return;
    }
    if (timing.checkReplacement) {
        timing.readerSwap = clips;
        clips->setAwaitingPrime(true);
    }
}

bool Session::primePlayingPages(ClipPlayback& clips, const TimingView& timing, const DriverClock& clock,
                                std::chrono::milliseconds timeout, bool includeWarp) {
    Transport requested;
    requested.locate(clock.sample);
    if (timing.settings.hasLoop && !clock.selectionPlayback)
        requested.loop(timing.loopBegin, timing.loopEnd, timing.settings.loopEnabled);
    requested.play();
    if (!requested.looping()) return clips.primeAt(requested, timeout, includeWarp);
    Transport loopHead = requested;
    loopHead.locate(timing.loopBegin);
    return clips.primeAt(requested, loopHead, timeout, includeWarp);
}

void Session::retryReaderSwap() {
    // The retry belongs to the current publication only. A newer edit or
    // Undo supersedes it without a queued callback for the obsolete graph.
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing || !timing->readerSwap) return;
    auto& swap = *timing->readerSwap;
    if (!swap.awaitingPrime()) return;
    DriverClock clock;
    if (!readDriverClock(clock)) return;
    // Terminal errors are reported through the session's normal diagnostics.
    // They must not leave the entire song playing an obsolete edit forever.
    if (!clock.playing || swap.readErrors() != 0 ||
        primePlayingPages(swap, *timing, clock, std::chrono::milliseconds(0), true))
        swap.setAwaitingPrime(false);
}

std::int64_t Session::tickAtSample(std::int64_t sample) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing) return 0;
    if (timing->followClock) {
        if (const auto cut = timing->followClock->publishedAt(sample))
            return ScenePlaybackClock{timing->tempo, {&*cut, 1}, timing->sampleRate}.tickAt(sample);
    }
    return timing->tempo.secondsToTicks(static_cast<double>(sample) / timing->sampleRate);
}

Session::RenderBlock::RenderBlock(Session& session) noexcept
    : session_(session), graph_(session.graph_.beginRender()) {
    session_.beginScopeRead();
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    if (timing) timing->applyLoop();
    session_.publishDriverClock();
}

double Session::RenderBlock::sampleRate() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->sampleRate : 0;
}
std::int32_t Session::RenderBlock::maxFrames() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->spec.maxFrames : 0;
}
Precision Session::RenderBlock::precision() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->spec.precision : Precision::Float32;
}
std::optional<double> Session::RenderBlock::externalTempoBpm() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->spec.externalTempoBpm : std::nullopt;
}
bool Session::RenderBlock::constantExternalTempo() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing && timing->spec.externalTempoBpm && timing->tempo.events.size() == 1 &&
           timing->tempo.events.front().posTicks == 0 &&
           timing->tempo.events.front().bpm == *timing->spec.externalTempoBpm;
}
std::optional<std::int64_t> Session::RenderBlock::loopBeginTick() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing && timing->settings.hasLoop ? std::optional<std::int64_t>{timing->settings.loopStartTicks} : std::nullopt;
}
std::optional<std::int64_t> Session::RenderBlock::loopEndTick() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing && timing->settings.hasLoop ? std::optional<std::int64_t>{timing->settings.loopEndTicks} : std::nullopt;
}
std::int64_t Session::RenderBlock::tick() const noexcept {
    return tickAtSample(session_.transport_.position());
}
std::int64_t Session::RenderBlock::tickAtSample(std::int64_t sample) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->renderClock().tickAt(sample) : 0;
}
double Session::RenderBlock::beatAtSample(std::int64_t sample) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing && sample > 0 ? timing->quartersAt(sample) : 0;
}
bool Session::RenderBlock::sourcesReadyAt(std::int64_t sample, std::int32_t frames,
                                         bool allowFailedSources) const noexcept {
    if (sample < 0) return false;
    Transport requested = session_.transport_; // this is the single driver, not the owner
    const auto selectionLength = sample == requested.position() ? requested.playbackRemaining() : 0;
    requested.locate(sample);
    if (selectionLength > 0) {
        requested.setPlaybackEnd(sample + selectionLength);
        frames = static_cast<std::int32_t>(std::min<std::int64_t>(frames, selectionLength));
    }
    requested.play();
    return sourcesReady(requested, frames, allowFailedSources);
}
bool Session::RenderBlock::sourcesReady(const Transport& requested, std::int32_t frames,
                                        bool allowFailedSources) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    if (!timing || frames <= 0 || frames > timing->spec.maxFrames || !timing->sourceReadiness)
        return false;
    Transport target = requested;
    if (timing->settings.hasLoop)
        target.retimeLoop(timing->loopBegin, timing->loopEnd, timing->settings.loopEnabled);
    return timing->sourceReadiness(target, frames, allowFailedSources);
}
std::int64_t Session::RenderBlock::sampleAtTick(std::int64_t tick) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->renderClock().sampleAt(tick) : 0;
}
double Session::RenderBlock::bpmAtTick(std::int64_t tick) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    return timing ? timing->renderClock().bpmAt(tick) : 0;
}
bool Session::RenderBlock::startPlayback(std::int64_t insertMarkerTick, bool recording) noexcept {
    const auto *timing = dynamic_cast<const TimingView *>(graph_.transportState());
    if (!timing || insertMarkerTick < 0)
        return false;
    const auto tick = timing->settings.songStartTicks.value_or(insertMarkerTick);
    const auto sample = sampleAtTick(tick);
    if (sample == std::numeric_limits<std::int64_t>::max())
        return false;
    std::int64_t numerator = 4, denominator = 4;
    for (std::size_t i = 0; i < timing->signatures.size(); ++i) {
        const auto& meter = timing->signatures[i];
        if (meter.posTicks > tick)
            break;
        numerator = meter.numerator;
        denominator = meter.denominator;
    }
    const double beatSamples = timing->sampleRate * 60.0 / timing->tempo.bpmAt(tick) * 4.0 /
                               static_cast<double>(denominator);
    const long double frames = static_cast<long double>(beatSamples) *
                               static_cast<long double>(numerator) *
                               static_cast<long double>(timing->settings.countInBars);
    if (!std::isfinite(beatSamples) || beatSamples <= 0 || numerator <= 0 ||
        frames > static_cast<long double>(std::int64_t{1} << 50))
        return false;
    timing->applyLoop();
    session_.transport_.locate(sample);
    session_.countInTail_ = false;
    if (recording && timing->settings.countInBars > 0) {
        session_.countInBeatSamples_ = beatSamples;
        session_.countInBeatsPerBar_ = numerator;
        session_.countInBars_ = timing->settings.countInBars;
        session_.countInDivisionsPerBeat_ = static_cast<std::int32_t>(std::max<std::int64_t>(1, 16 / denominator));
        session_.clickEnvelope_ = 0;
        session_.clickWasPlaying_ = false;
        session_.transport_.countIn(
            std::max<std::int64_t>(1, static_cast<std::int64_t>(std::llround(frames))));
    } else
        session_.transport_.play();
    session_.publishDriverClock();
    return true;
}
CountInPosition Session::RenderBlock::countInPosition() const noexcept {
    if (session_.transport_.countInRemaining() == 0 || session_.countInBars_ == 0)
        return {};
    const auto divisions = session_.countInDivisionsPerBeat_;
    const auto perBar = session_.countInBeatsPerBar_ * divisions;
    const auto elapsed = session_.transport_.countInElapsed();
    // Find the last display boundary reached on the sample clock. At a beat
    // boundary the rounding is the same as for the click's unshifted grid.
    std::int64_t step = 0;
    auto end = perBar * session_.countInBars_;
    while (step + 1 < end) {
        const auto middle = step + (end - step) / 2;
        const auto boundary = std::llround(static_cast<double>(middle) / divisions * session_.countInBeatSamples_);
        if (boundary <= elapsed)
            step = middle;
        else
            end = middle;
    }
    return {static_cast<int>(step / perBar) - session_.countInBars_,
            static_cast<int>((step % perBar) / divisions) + 1,
            static_cast<int>(step % divisions) + 1};
}
namespace {
struct RecordingDriverSlice {
    std::int32_t frames;
    RecordingPunch punch = RecordingPunch::Within;
    RecordingPunchWindow punchWindow{};
};
template<class Timing>
RecordingDriverSlice recordingDriverSlice(std::int32_t frames, const Timing* timing,
                                          const Transport& transport, bool captureRecording) noexcept {
    RecordingDriverSlice slice{frames};
    const auto remaining = transport.countInRemaining();
    auto& [prefix, punch, punchWindow] = slice;
    if (remaining > 0 && remaining < prefix && timing)
        prefix = static_cast<std::int32_t>(remaining);
    if (timing && captureRecording) {
        const bool looping = transport.looping();
        if (timing->settings.punchIn) {
            const auto begin = looping ? transport.loopBegin() : timing->loopBegin;
            punchWindow.in = RecordingPunchWindow::Boundary{begin, timing->settings.loopStartTicks};
        }
        // Loop already wraps at this end. Let the recorder keep every pass.
        if (timing->settings.punchOut && !looping)
            punchWindow.out = RecordingPunchWindow::Boundary{timing->punchOutSample, timing->settings.loopEndTicks};
        if (transport.playing() && punchWindow.active()) {
            const auto position = transport.sampleAt(0);
            if (punchWindow.out && position >= punchWindow.out->sample)
                punch = RecordingPunch::After;
            else if (punchWindow.in && position < punchWindow.in->sample)
                punch = RecordingPunch::Before;
            const auto &boundary = punch == RecordingPunch::Before ? punchWindow.in : punchWindow.out;
            if (boundary && boundary->sample > position && boundary->sample - position < prefix)
                prefix = static_cast<std::int32_t>(boundary->sample - position);
        }
        if (looping)
            punchWindow = {}; // only linear takes use these bounds for placement
    }
    return slice;
}
} // namespace

bool Session::RenderBlock::process(const AudioIo& io, bool captureRecording) noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    if (!session_.formatPlayable_ || !graph_.valid() ||
        io.frames <= 0 || io.numIn < 0 || io.numOut < 0 ||
        (timing && io.frames > timing->spec.maxFrames)) {
        if (captureRecording) session_.recording_->observeStopped();
        // A stopped device uses an empty callback to consume the meter's
        // pending reset. It renders no graph and advances no transport.
        if (io.frames == 0) session_.mainLoudness_.process(io);
        if (io.frames > 0) {
            SilenceProcessor silence;
            silence.process(io);
        }
        return false;
    }
    auto* launchAudio = timing ? timing->launchAudio.get() : nullptr;
    auto* launchDriver = session_.launchAudioDriver_.get();
    if (launchAudio && launchDriver)
        launchAudio->startIfQueued(*launchDriver, timing->launchBlock(io.frames), session_.transport_);
    if (timing && timing->followClock) {
        LaunchSceneTransition update;
        if (timing->beginFollowBlock(io.frames, update) && sceneObserver_ && io.streamTimeSamples >= 0 &&
            io.streamTimeSamples <= std::numeric_limits<std::int64_t>::max() - io.frames)
            sceneObserver_(sceneObserverContext_, update, io.streamTimeSamples);
    }
    const auto& transport = session_.transport_;
    const auto remaining = transport.countInRemaining();
    auto [prefix, punch, punchWindow] = recordingDriverSlice(io.frames, timing, transport, captureRecording);
    const auto selectionRemaining = transport.playing() ? transport.playbackRemaining() : 0;
    if (selectionRemaining > 0 && selectionRemaining < prefix)
        prefix = static_cast<std::int32_t>(selectionRemaining);
    if ((remaining > 0 || prefix < io.frames) && timing &&
        (static_cast<std::size_t>(io.numIn) > timing->inputSlice.size() ||
         static_cast<std::size_t>(io.numOut) > timing->outputSlice.size() ||
         io.streamTimeSamples < 0 ||
         io.streamTimeSamples > std::numeric_limits<std::int64_t>::max() - io.frames)) {
        if (captureRecording) session_.recording_->observeStopped();
        SilenceProcessor silence;
        silence.process(io);
        return false;
    }
    if (prefix < io.frames && timing) {
        // Bounds and the whole physical stream interval were validated before
        // rendering either half. No heap work or new graph acquisition.
        AudioIo lead = io;
        lead.frames = prefix;
        if (!process(lead, captureRecording))
            return false;
        for (std::int32_t channel = 0; channel < io.numIn; ++channel)
            timing->inputSlice[static_cast<std::size_t>(channel)] =
                io.in && io.in[channel] ? io.in[channel] + prefix : nullptr;
        for (std::int32_t channel = 0; channel < io.numOut; ++channel) {
            const auto c = static_cast<std::size_t>(channel);
            timing->outputSlice[c] = io.out && io.out[channel] ? io.out[channel] + prefix : nullptr;
            timing->outputSlice64[c] =
                io.out64 && io.out64[channel] ? io.out64[channel] + prefix : nullptr;
        }
        AudioIo tail = io;
        tail.frames -= prefix;
        tail.streamTimeSamples += prefix;
        tail.in = io.in ? timing->inputSlice.data() : nullptr;
        tail.out = io.out ? timing->outputSlice.data() : nullptr;
        tail.out64 = io.out64 ? timing->outputSlice64.data() : nullptr;
        return process(tail, captureRecording);
    }
    session_.playbackRunning_.store(session_.transport_.playing(), std::memory_order_release);
    AudioIo block = io;
    std::span<const std::int64_t> midiReplaceTracks;
    if (timing) {
        block.transport = &timing->blockInfo;
        block.exporting = timing->spec.exporting;
        auto* capture = captureRecording && timing->spec.performanceState && !timing->spec.exporting
            ? session_.midiInputCapture_.get() : nullptr;
        const auto* playClock = timing->playQuantizeClock ? &*timing->playQuantizeClock : nullptr;
        session_.midiInput_->render(graph_, io, timing->midiInputRoutes, timing->midiHistories, session_.transport_,
                                    {{}, 0, playClock, timing->scales ? &*timing->scales : nullptr}, capture, punch, punchWindow);
        if (capture) midiReplaceTracks = capture->replacingTracks();
        session_.midiInput_->renderPreview(graph_, io.frames, timing->midiPreviewRoutes, timing->sampleRate);
    }
    const auto* midiSink = timing && timing->spec.performanceState && !block.exporting && !io.exporting &&
                           io.streamTimeSamples >= 0 &&
                           io.streamTimeSamples <= std::numeric_limits<std::int64_t>::max() - io.frames
        ? io.midiHardware : nullptr;
    if (midiSink && session_.midiHardwareRouting_ != timing->midiHardwareRouting) {
        session_.midiHardwareRouting_ = timing->midiHardwareRouting;
        if (midiSink->reset) midiSink->reset(midiSink->context);
    }
    struct RenderContext {
        RenderBlock& driver;
        const AudioIo& block;
        const TimingView* timing;
        InputMonitors* monitors;
        const MidiHardwareSink* midi;
        std::span<const std::int64_t> midiReplaceTracks;
    };
    RenderContext renderContext{*this, block, timing, timing ? timing->inputMonitors.get() : nullptr,
                                midiSink, midiReplaceTracks};
    const auto render = [](void* raw, std::span<const std::int64_t> tracks,
                           std::span<const std::int64_t> resampling, const AudioIo* mainOutput) noexcept {
        const auto& call = *static_cast<RenderContext*>(raw);
        auto& liveSession = call.driver.session_;
        liveSession.recordingAudioTracks_ = tracks;
        liveSession.recordingMidiReplaceTracks_ = call.midiReplaceTracks;
        if (call.monitors) {
            call.monitors->input = call.block.in;
            call.monitors->channels = call.block.numIn;
        }
        liveSession.midiHardwareSink_ = call.midi;
        liveSession.midiHardwareStreamSample_ = call.block.streamTimeSamples;
        auto* runtime = call.timing ? call.timing->launchAudio.get() : nullptr;
        auto* launcher = liveSession.launchAudioDriver_.get();
        if (runtime && launcher) {
            runtime->begin(*launcher, call.timing->launchBlock(call.block.frames), liveSession.transport_,
                           call.block.streamTimeSamples, call.driver.launchObserverContext_, call.driver.launchObserver_,
                           call.driver.sceneObserverContext_, call.driver.sceneObserver_, call.driver.launchCapture_);
            // A global Back can also be performed inside begin(), after a Follow.
            // Capture the heard sample, which need not be on the authored map.
            if (call.timing->clockReturn) {
                const auto cut = *call.timing->clockReturn;
                call.timing->clockReturn.reset();
                if (call.driver.launchCapture_)
                    call.driver.launchCapture_->noteClockReturn(cut.sample, cut.tick);
            }
        } else if (launcher) {
            launcher->suspend();
        }
        const bool rendered = call.driver.graph_.process(call.block, resampling);
        if (runtime && launcher) runtime->finish(*launcher);
        liveSession.midiHardwareSink_ = nullptr;
        liveSession.recordingAudioTracks_ = {};
        liveSession.recordingMidiReplaceTracks_ = {};
        if (call.monitors) {
            call.monitors->input = nullptr;
            call.monitors->channels = 0;
        }
        return rendered && (!mainOutput || call.driver.graph_.copyMainOutput(*mainOutput));
    };
    const auto copyTrackTap = [](void* raw, const rows::TrackAudioInput& input,
                                 std::span<const std::int64_t> receivers, const AudioIo& output) noexcept {
        const auto& call = *static_cast<RenderContext*>(raw);
        return call.driver.graph_.copyTrackRecordingTap(input, receivers, output);
    };
    const auto hasTrackTap = [](void* raw, const rows::TrackAudioInput& input,
                                std::span<const std::int64_t> receivers) noexcept {
        const auto& call = *static_cast<RenderContext*>(raw);
        return call.driver.graph_.hasTrackRecordingTap(input, receivers);
    };
    const auto slice = captureRecording
        ? session_.recording_->captureAndRender(io, transport, punch, punchWindow,
                                               timing ? &timing->tempo : nullptr, graph_.generation(),
                                               {&renderContext, render, copyTrackTap, hasTrackTap})
        : AudioInputRecorder::SliceResult{render(&renderContext, {}, {}, nullptr), false};
    // MIDI can still report Recording after a locate outside the punch. Only
    // a playing slice inside the punch can contribute to the capture gate.
    const bool capturing = captureRecording
        ? slice.captured || (transport.playing() && punch == RecordingPunch::Within &&
                             session_.midiInputCapture_->state() == MidiCaptureState::Recording)
        : transport.playing() && session_.recordingForDevices_.load(std::memory_order_acquire);
    if (!slice.rendered) return false;
    session_.noteClickCapture(capturing);
    session_.mainLoudness_.process(block);
    const bool rollingClick = timing && timing->settings.metronome && session_.transport_.playing() &&
                              (!timing->settings.metronomeOptions.recordingOnly || session_.recordingClickPending());
    struct ClickContext { Session* session; const TimingView* timing; bool rolling; };
    ClickContext click{&session_, timing, rollingClick};
    CueMonitor::Click renderClick;
    if (timing && (session_.transport_.countInRemaining() > 0 || session_.countInTailActive() || rollingClick)) {
        renderClick.context = &click;
        renderClick.render = [](void* context, const AudioIo& cueIo) noexcept {
            const auto& call = *static_cast<ClickContext*>(context);
            if (call.session->transport_.countInRemaining() > 0)
                call.session->renderCountIn(*call.timing, cueIo);
            else
                call.session->renderMetronome(*call.timing, cueIo, call.rolling);
        };
    } else if (timing)
        session_.renderMetronome(*timing, AudioIo{}, false);
    session_.cueMonitor_.process(session_.graph_, block, renderClick);
    // Main has moved to its physical pair and Cue has been mixed. Neither the
    // Main meters nor an internal recording should see a hardware feed.
    if (!block.exporting && !io.exporting) graph_.mixExternalOutputs(block);
    session_.transport_.advance(io.frames);
    if (remaining > 0 && session_.transport_.countInRemaining() == 0 &&
        session_.transport_.playing()) {
        // This callback ended the count-in (a crossing callback was split
        // there). Its delayed grid may owe clicks to the start of the roll.
        session_.countInTail_ = true;
        session_.countInTailRevision_ = session_.transport_.revision();
        session_.countInTailTotal_ = session_.transport_.countInElapsed();
        session_.countInTailLag_ = session_.countInLag(session_.graph_.renderedLatency());
    }
    session_.publishDriverClock();
    return true;
}

void Session::RenderBlock::processDropout(std::int64_t streamStart, std::int32_t frames,
                                          bool captureRecording) noexcept {
    if (!session_.formatPlayable_ || !graph_.valid() || frames <= 0 || streamStart < 0 ||
        streamStart > std::numeric_limits<std::int64_t>::max() - frames) {
        if (captureRecording) session_.recording_->observeStopped();
        return;
    }
    auto& transport = session_.transport_;
    const auto* timing = dynamic_cast<const TimingView*>(graph_.transportState());
    const bool hadCountIn = transport.countInRemaining() > 0;
    // Count-in and punch boundaries can cut a gap exactly like an ordinary
    // buffer. Advancing them here neither renders plug-ins nor fills scratch.
    while (frames > 0) {
        const auto [count, punch, window] = recordingDriverSlice(frames, timing, transport, captureRecording);
        if (captureRecording) {
            AudioIo missing;
            missing.frames = count;
            missing.streamTimeSamples = streamStart;
            // Pass the missing interval through the same span and punch tracking as
            // a rendered slice. Queued MIDI input stays available to the next render.
            if (timing && timing->spec.performanceState && !timing->spec.exporting) {
                auto& midi = *session_.midiInputCapture_;
                midi.beginSlice(missing, transport, session_.midiInput_->epoch(), punch, window);
                midi.endSlice();
            }
            session_.recording_->captureDropout(missing, transport, punch, window,
                                                timing ? &timing->tempo : nullptr, graph_.generation());
        }
        transport.advance(count);
        streamStart += count;
        frames -= count;
    }
    if (hadCountIn && transport.countInRemaining() == 0)
        session_.countInTail_ = false;
    session_.playbackRunning_.store(transport.playing(), std::memory_order_release);
    session_.publishDriverClock();
}

void Session::process(const AudioIo& io) noexcept {
    auto block = beginRender();
    (void)block.process(io);
}

void Session::processDropout(std::int64_t streamStart, std::int32_t frames) noexcept {
    auto block = beginRender();
    block.processDropout(streamStart, frames);
}

bool Session::postLaunchGesture(std::span<const LaunchRequest> requests) noexcept {
    if (audio::onAudioThread) return false;
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!launchAudioDriver_ || !timing || !timing->launchAudio) return false;
    for (const auto& request : requests)
        if (request.kind == LaunchRequestKind::ScenePress && request.scene && timing->launchAudio->sceneClock(*request.scene))
            return false;
    if ((hasPerformedSceneClock() || sceneClockPending()) && std::ranges::any_of(requests, [](const LaunchRequest& request) {
            return request.kind == LaunchRequestKind::BackToArrangement && !request.track;
        })) {
        // Do not retire an audible or queued clock for a stale or refused gesture.
        if (requests.size() != 1 || requests.front().incarnation != timing->launchAudio->incarnation() ||
            !std::isfinite(requests.front().velocity) || !launchAudioDriver_->canPost(1)) return false;
        const auto* store = adi::detail::appliedSourceStore(appliedSource_);
        if (sceneClockPending()) {
            auto request = requests.front();
            const auto staged = preparedScene_;
            request.preparedSceneToken = staged->token;
            if (!launchAudioDriver_->post(std::span<const LaunchRequest>(&request, 1))) return false;
            const auto sample = timing->sampleForTick(staged->tick);
            const auto maxFrames = timing->spec.maxFrames;
            DriverClock origin;
            bool retired = false;
            if (store && readDriverClock(origin)) {
                const std::function<bool()> guard = [&] {
                    DriverClock latest;
                    return launchAudioDriver_->performedSceneToken() < staged->token && readDriverClock(latest) &&
                        latest.revision == origin.revision && latest.sample <= sample &&
                        (!latest.playing || sample - latest.sample >= maxFrames);
                };
                try { retired = restoreArrangementClock(*store, guard); }
                catch (...) { retired = false; }
            }
            if (!retired) retireSceneClockAfterToken_ = std::max(retireSceneClockAfterToken_, staged->token);
            return true;
        }
        try { return store && restoreArrangementClock(*store) && launchAudioDriver_->post(requests); }
        catch (...) { return false; }
    }
    const auto cancelsPrepared = [](const LaunchRequest& request) {
        return request.kind == LaunchRequestKind::StopTrack || request.kind == LaunchRequestKind::StopAll ||
            request.kind == LaunchRequestKind::BackToArrangement;
    };
    const auto preparedToken = timing->preparedScene ? timing->preparedScene->token : preparedSceneToken_;
    if (preparedToken > launchAudioDriver_->performedSceneToken() &&
        std::ranges::any_of(requests, cancelsPrepared)) {
        std::array<LaunchRequest, LaunchGestureQueue::capacity> stamped;
        if (requests.size() > stamped.size()) return false;
        const auto gesture = std::span(stamped).first(requests.size());
        std::ranges::copy(requests, gesture.begin());
        for (auto& request : gesture)
            if (cancelsPrepared(request)) request.preparedSceneToken = preparedToken;
        return launchAudioDriver_->post(gesture);
    }
    return launchAudioDriver_->post(requests);
}

bool Session::submitLaunchGesture(std::span<const LaunchRequest> requests) {
    if (audio::onAudioThread) return false;
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!launchAudioDriver_ || !timing || !timing->launchAudio) return false;
    const auto* store = adi::detail::appliedSourceStore(appliedSource_);
    // Global Back to Arrangement handles withdrawal and the late deadline in postLaunchGesture.
    if (requests.size() == 1 && requests.front().kind == LaunchRequestKind::StopAll && sceneClockPending()) {
        if (requests.front().incarnation != timing->launchAudio->incarnation() ||
            !postLaunchGesture(requests)) return false;
        // Keep the stop queued even when the clock has reached its publish deadline.
        if (store) (void)cancelPreparedScene(*store, preparedScene_->scene);
        return true;
    }
    const auto cancel = std::ranges::find_if(requests, [&](const LaunchRequest& request) {
        return request.kind == LaunchRequestKind::CancelScene && preparedScene_ &&
            request.scene == preparedScene_->scene && preparedScene_->token > launchAudioDriver_->performedSceneToken();
    });
    if (cancel != requests.end())
        return requests.size() == 1 && cancel->incarnation == timing->launchAudio->incarnation() &&
            store && cancelPreparedScene(*store, *cancel->scene);
    const auto clockRequest = std::ranges::find_if(requests, [&](const LaunchRequest& request) {
        return request.kind == LaunchRequestKind::ScenePress && request.scene &&
            timing->launchAudio->sceneClock(*request.scene);
    });
    if (clockRequest == requests.end()) return postLaunchGesture(requests);
    if (requests.size() != 1 || clockRequest->incarnation != timing->launchAudio->incarnation()) return false;
    DriverClock origin;
    if (!store || !readDriverClock(origin)) return false;
    // One full driver buffer of lead allows this new clock and its media to
    // publish together. The owner preparation rechecks that against the
    // completed driver position before the candidate can publish.
    const auto lead = origin.playing ? timing->spec.maxFrames : 0;
    if (origin.sample > std::numeric_limits<std::int64_t>::max() - lead) return false;
    const auto earliest = origin.sample + lead;
    auto tick = timing->tempo.secondsToTicks(static_cast<double>(earliest) / timing->sampleRate);
    if (timing->sampleForTick(tick) < earliest && tick < std::numeric_limits<std::int64_t>::max()) ++tick;
    const auto grid = timing->settings.launchQuantization.value_or(timing->launchAudio->globalQuantization());
    const auto boundary = launch_quantize::nextGridTick(tick, grid, timing->signatures);
    return boundary && prepareSceneLaunch(*store, *clockRequest->scene, *boundary, clockRequest->velocity);
}

bool Session::postLaunchClipGainEdit(const LaunchClipGainEdit& edit) noexcept {
    if (audio::onAudioThread) return false;
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    return launchAudioDriver_ && timing && timing->launchAudio &&
        timing->launchAudio->postGainEdit(*launchAudioDriver_, edit);
}

bool Session::postLaunchClipRegionEdit(const LaunchClipRegionEdit& edit) noexcept {
    if (audio::onAudioThread) return false;
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    DriverClock clock;
    if (!launchAudioDriver_ || !timing || !timing->launchAudio || !readDriverClock(clock)) return false;
    const auto& audio = *timing->launchAudio;
    if (timing->preparedScene && sceneClockPending() && timing->preparedScene->tempoBpm > 0) {
        const auto cut = timing->sampleForTick(timing->preparedScene->tick);
        if (cut > 0) {
            const auto& before = audio.mediaAt(cut-1);
            const auto& after = audio.mediaAt(cut);
            const auto view = before->view();
            const auto slot = std::ranges::find(view.slots,edit.clip,&LaunchSlot::clip);
            if (before->bpm() != after->bpm() && slot != view.slots.end() && slot->track == edit.track &&
                unpinnedNativeOneShot(*before,*slot) && retainsTrack(view,edit.track,timing->preparedScene->scene))
                return false;
        }
    }
    return audio.postRegionEdit(*launchAudioDriver_,edit,clock.sample);
}

bool Session::postLaunchClipSourceEdit(const LaunchClipSourceEdit& edit,
                                       std::unique_ptr<LaunchAudioClip>& replacement) noexcept {
    if (audio::onAudioThread) return false;
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    DriverClock clock;
    return launchAudioDriver_ && timing && timing->launchAudio && readDriverClock(clock) && clock.playing &&
        timing->launchAudio->postSourceEdit(*launchAudioDriver_, edit, replacement);
}

bool Session::launchSourceEditReserved() const noexcept {
    return launchAudioDriver_ && launchAudioDriver_->sourceEditReserved();
}

std::uint64_t Session::launchIncarnation() const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    return timing && timing->launchAudio ? timing->launchAudio->incarnation() : 0;
}

bool Session::readLaunchStatus(std::span<LaunchTrackStatus> tracks, LaunchStatusHeader& header) const noexcept {
    return launchAudioDriver_ && launchAudioDriver_->readStatus(tracks, header);
}

bool Session::enqueueMidiInput(std::int64_t sample, const Event& event, std::int64_t inputSample,
                               std::uint64_t port, std::int64_t lateFrames) noexcept {
    return midiInput_->push(sample, event, inputSample < 0 ? sample : inputSample, port, lateFrames);
}
void Session::resetMidiInput() noexcept {
    midiInput_->reset();
}

std::optional<Session::MidiRecordMonitor> Session::midiRecordMonitor(std::int64_t track) const {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    const auto* graph = graph_.currentGraph();
    if (!live_ || !timing || !graph || track <= 0) return std::nullopt;
    for (const auto& route : timing->midiInputRoutes) {
        if (route.monitorTrack != track || !route.processes) continue;
        const auto instrument = graph->find(*route.node);
        if (instrument != kInvalidNode)
            return MidiRecordMonitor{std::max(0, graph->arrivalOf(instrument)), route.blockedRanges};
    }
    return std::nullopt;
}

bool Session::midiHistoryAvailable(std::int64_t track) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!live_ || !timing) return false;
    return std::any_of(timing->midiHistories.begin(), timing->midiHistories.end(), [track](const auto& input) {
        return (track == 0 || input.history->memory.trackId() == track) &&
               input.history->memory.hasCapturableEventsAfter(input.history->consumed);
    });
}

bool Session::readMidiHistories(std::vector<MidiMemorySnapshot>& output, std::string& error) const {
    output.clear();
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (live_ && timing) {
        const auto before = midiInput_->historyRevision();
        if ((before & 1) != 0) {
            error = "A MIDI input block is arriving. Try Capture MIDI again.";
            return false;
        }
        for (const auto& input : timing->midiHistories) {
            const auto& history = input.history;
            if (!history->memory.hasEventsAfter(history->consumed)) continue;
            MidiMemorySnapshot snapshot;
            if (!history->memory.snapshot(snapshot, error)) {
                output.clear();
                return false;
            }
            std::erase_if(snapshot.events, [&](const auto& event) { return event.serial < history->consumed; });
            if (!snapshot.events.empty()) output.push_back(std::move(snapshot));
        }
        if (midiInput_->historyRevision() != before) {
            output.clear();
            error = "MIDI input changed during Capture. Try Capture MIDI again.";
            return false;
        }
    }
    if (!output.empty()) return true;
    error = "No recent MIDI input on an armed or input-monitored track.";
    return false;
}

void Session::consumeMidiHistories(std::span<const MidiMemorySnapshot> snapshots) noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing) return;
    for (const auto& snapshot : snapshots) {
        if (snapshot.events.empty()) continue;
        const auto found = std::find_if(timing->midiHistories.begin(), timing->midiHistories.end(), [&](const auto& input) {
            return input.history->inputId == snapshot.inputId;
        });
        if (found != timing->midiHistories.end())
            found->history->consumed = std::max(found->history->consumed, snapshot.events.back().serial + 1);
    }
}

const LiveMidiInput::PreviewRoute* Session::midiPreviewRoute(std::int64_t track) const noexcept {
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!live_ || !timing || track <= 0)
        return nullptr;
    for (const auto& route : timing->midiPreviewRoutes)
        if (route.track == track)
            return &route;
    return nullptr;
}

bool Session::previewMidiNote(std::int64_t track, int key, int velocity, bool held) noexcept {
    const auto* route = midiPreviewRoute(track);
    return route && midiInput_->preview(*route, key, velocity, held);
}

void Session::stopMidiPreview() noexcept { midiInput_->stopPreview(); }

std::array<std::uint64_t, 2> Session::midiKeysSounding(std::int64_t track) const noexcept {
    const auto* route = midiPreviewRoute(track);
    if (!route) return {};
    const auto* timing = dynamic_cast<const TimingView*>(graph_.currentTransportState());
    if (!timing) return {};
    const auto found = timing->rackInstruments.find(track);
    if (found == timing->rackInstruments.end()) return route->node->heldNotes().keyMask();
    std::array<std::uint64_t, 2> keys{};
    for (const auto* child : found->second) {
        const auto mask = child->heldNotes().keyMask();
        keys[0] |= mask[0];
        keys[1] |= mask[1];
    }
    return keys;
}

void Session::clearMidiPreviewDevice() noexcept {
    midiInput_->clearPreviewDevice();
    for (auto& [node, voice] : midiPreviewVoices_) {
        (void)node;
        voice = {};
    }
}

bool Session::startMidiInputCapture(std::span<const std::int64_t> tracks, std::string& error, bool overdub) {
    if (!loaded_ || !live_ || !spec_.performanceState || spec_.exporting || tracks.empty() || tracks.size() > 256) {
        error = "MIDI capture needs a live project and between 1 and 256 armed tracks";
        return false;
    }
    std::set<std::int64_t> seen;
    for (const auto id : tracks) {
        const auto track = std::find_if(model_.tracks.begin(), model_.tracks.end(),
            [id](const rows::Track& t) { return t.id == id; });
        if (id <= 0 || track == model_.tracks.end() || !recordArmed(*track) ||
            (track->kind != "midi" && track->kind != "instrument") || !seen.insert(id).second) {
            error = "MIDI capture needs distinct armed MIDI or instrument tracks";
            return false;
        }
    }
    if (!midiInputCapture_->start({tracks.begin(), tracks.end()}, spec_.sampleRate, overdub)) {
        error = "finish and drain the previous MIDI capture first";
        return false;
    }
    error.clear();
    return true;
}

void Session::finishMidiInputCapture() noexcept {
    midiInputCapture_->deviceStopped();
}

// DF-E6 (a). The count-in clicks on the clock the listener hears, the same
// latency-compensated clock as the rolling metronome: with L samples of
// render latency every count-in beat sounds L samples late, as bar one's
// program and accent do, so the last count-in beat and bar one are exactly
// one beat apart. Delay compensation keeps every track in sync, and the
// count-in runs up to bar one, where recording starts; the transport and the
// recorded take still start when the count-in ends, unchanged.
// DF-E6 (b) is the director's decision: when L is more than one beat the
// count-in keeps today's immediate grid (no lag here) and the roll's
// metronome waits for the compensated bar one, as before.
std::int64_t Session::countInLag(std::int32_t latency) const noexcept {
    return latency > 0 && static_cast<double>(latency) <= countInBeatSamples_ ? latency : 0;
}
bool Session::countInTailActive() const noexcept {
    return countInTail_ && transport_.playing() &&
           transport_.revision() == countInTailRevision_ &&
           transport_.streamedFrames() < countInTailLag_;
}
void Session::triggerClick(bool accent, const TimingView& timing) noexcept {
    const auto& metronome = timing.settings.metronomeOptions;
    clickVoice_ = {metronome.sound, kMetronomeNominalAmplitude * metronomeLevelGain(metronome.levelDb),
                   clickDecay(metronome, timing.sampleRate)};
    clickPhase_ = 0;
    clickEnvelope_ = clickVoice_.amplitude;
    switch (clickVoice_.sound) {
    case MetronomeSound::Wood: clickFrequency_ = accent ? 1200 : 690; break;
    case MetronomeSound::Click: clickFrequency_ = accent ? 2400 : 1600; break;
    case MetronomeSound::Classic: clickFrequency_ = accent ? 1760 : 880; break;
    }
}
double Session::nextClickSample(double rate) noexcept {
    const double fundamental = std::sin(clickPhase_);
    double shape = fundamental;
    if (clickVoice_.sound == MetronomeSound::Wood)
        shape = 0.6 * fundamental - 0.4 * std::sin(3 * clickPhase_);
    else if (clickVoice_.sound == MetronomeSound::Click)
        shape = 0.65 * fundamental + 0.25 * std::sin(2 * clickPhase_) + 0.1 * std::sin(3 * clickPhase_);
    clickPhase_ += 2 * std::numbers::pi * clickFrequency_ / rate;
    if (clickPhase_ >= 2 * std::numbers::pi)
        clickPhase_ -= 2 * std::numbers::pi;
    const double value = softCeilingClick(shape * clickEnvelope_);
    clickEnvelope_ *= clickVoice_.decay;
    return value;
}
// One count-in frame at `heard` frames after the first heard count-in beat;
// before that beat it only carries the (silent) envelope on.
double Session::countInClick(std::int64_t heard, const TimingView& timing) noexcept {
    if (heard >= 0) {
        const auto beat = static_cast<std::int64_t>(
            std::llround(static_cast<double>(heard) / countInBeatSamples_));
        const auto boundary = static_cast<std::int64_t>(
            std::llround(static_cast<double>(beat) * countInBeatSamples_));
        if (heard == boundary)
            triggerClick(beat % countInBeatsPerBar_ == 0, timing);
    }
    return nextClickSample(timing.sampleRate);
}
void Session::renderCountIn(const TimingView &timing, const AudioIo &io) noexcept {
    const auto heard = transport_.countInElapsed() - countInLag(graph_.renderedLatency());
    for (std::int32_t frame = 0; frame < io.frames; ++frame) {
        const double value = countInClick(heard + frame, timing);
        for (std::int32_t channel = 0; channel < io.numOut; ++channel) {
            if (io.out && io.out[channel])
                io.out[channel][frame] += static_cast<float>(value);
            if (io.out64 && io.out64[channel])
                io.out64[channel][frame] += value;
        }
    }
}
void Session::noteClickCapture(bool capturing) noexcept {
    if (clickCaptureRevision_ != transport_.revision()) {
        clickCaptureRevision_ = transport_.revision();
        clickCaptureEdgeCount_ = 0;
    }
    const bool wasCapturing = clickCaptureEdgeCount_ && clickCaptureEdges_[clickCaptureEdgeCount_ - 1].capturing;
    if (capturing == wasCapturing)
        return;
    if (clickCaptureEdgeCount_ == clickCaptureEdges_.size()) {
        // If more than 32 takes fit inside the delay, drop the earliest edge.
        // An unheard frame older than the retained history is treated as silent.
        std::move(clickCaptureEdges_.begin() + 1, clickCaptureEdges_.end(), clickCaptureEdges_.begin());
        --clickCaptureEdgeCount_;
    }
    clickCaptureEdges_[clickCaptureEdgeCount_++] = {transport_.streamedFrames(), capturing};
}

bool Session::recordingClickPending() const noexcept {
    if (clickCaptureEdgeCount_ == 0)
        return false;
    const auto& lastEdge = clickCaptureEdges_[clickCaptureEdgeCount_ - 1];
    return lastEdge.capturing || transport_.streamedFrames() - lastEdge.streamFrame < graph_.renderedLatency();
}

void Session::renderMetronome(const TimingView& timing, const AudioIo& io, bool rollingClick) noexcept {
    const bool tail=countInTailActive();
    if((!rollingClick && !tail) || !transport_.playing()) {
        clickEnvelope_=0;clickWasPlaying_=false;countInTail_=false;return;
    }
    const auto tempo=timing.renderClock();const double rate=timing.sampleRate;
    const auto latency=graph_.renderedLatency();
    const auto options = timing.settings.metronomeOptions;
    const auto captureEdges = std::span{clickCaptureEdges_}.first(options.recordingOnly ? clickCaptureEdgeCount_ : 0);
    auto edge = captureEdges.begin();
    bool clickAllowed = !options.recordingOnly;
    const auto streamFrame = transport_.streamedFrames();
    // Heard count-in clock of this callback's first frame (DF-E6 (a)).
    const auto heard=countInTailTotal_-countInTailLag_+transport_.streamedFrames();
    std::int64_t previous = -1, beatTick = 0;
    double boundary = 0, nextBoundary = 0;
    bool accented = false;

    for(std::int32_t i=0;i<io.frames;++i) {
        const auto sample=transport_.delayedSample(i,latency);
        if(sample<0 && tail && heard+i<countInTailTotal_) {
            // The compensated program is not heard yet: the count-in's last
            // clicks and their decay play on, on the count-in grid.
            const double click=countInClick(heard+i,timing);
            for(std::int32_t c=0;c<std::min<std::int32_t>(io.numOut,2);++c) {
                if(io.out && io.out[c])io.out[c][i]+=static_cast<float>(click);
                if(io.out64 && io.out64[c])io.out64[c][i]+=click;
            }
            clickWasPlaying_=false;continue;
        }
        if (!rollingClick) {
            clickEnvelope_ = 0;
            clickWasPlaying_ = false;
            countInTail_ = false;
            return;
        }
        // Capture edges are stored on the undelayed driver clock.
        while (edge != captureEdges.end() && edge->streamFrame - streamFrame <= i - latency)
            clickAllowed = (edge++)->capturing;
        if (sample < 0 || !clickAllowed) {
            clickWasPlaying_ = false;
            clickEnvelope_ = 0;
            previous = -1;
            continue;
        }
        if (previous < 0 || sample - 1 != previous || static_cast<double>(sample) >= nextBoundary) {
            const auto tick = tempo.tickAt(sample);
            const auto meters = timing.metersAt(sample);
            const auto* firstMeter = meters.data();
            const auto* endOfMeters = firstMeter + meters.size();
            const auto* nextMeter = std::upper_bound(firstMeter, endOfMeters, tick,
                [](auto at, const auto& meter) { return at < meter.posTicks; });
            const auto rawMeter = nextMeter == firstMeter ? rows::TimeSignature{} : *(nextMeter - 1);
            const bool validMeter = rawMeter.numerator > 0 && rawMeter.numerator <= 255 &&
                                    rawMeter.denominator > 0 && rawMeter.denominator <= 128 &&
                                    (textproj::kWhole % rawMeter.denominator) == 0 && rawMeter.posTicks >= 0;
            const auto meter = validMeter ? rawMeter : rows::TimeSignature{};
            const auto signatureBeat = textproj::kWhole / meter.denominator;
            const auto barTicks = signatureBeat * meter.numerator;
            const auto barStart = tick - (tick - meter.posTicks) % barTicks;
            const auto selected = metronomeDivisions[static_cast<std::size_t>(options.rhythm)].ticks;
            const auto interval = options.rhythm == MetronomeRhythm::Bar ? barTicks :
                selected > 0 && metronomeRhythmFits(options.rhythm, barTicks) ? selected : signatureBeat;
            beatTick = tick - (tick - barStart) % interval;
            accented = beatTick == barStart;
            boundary = tempo.ticksToSeconds(beatTick) * rate;
            auto nextTick = beatTick + std::min(interval, std::numeric_limits<std::int64_t>::max() - beatTick);
            if (nextMeter != endOfMeters) nextTick = std::min(nextTick, nextMeter->posTicks);
            nextBoundary = std::nextafter(tempo.ticksToSeconds(nextTick) * rate,
                                          -std::numeric_limits<double>::infinity());
            if (!tempo.cuts.empty()) {
                const auto* current = tempo.atSample(sample);
                const auto* next = current ? current + 1 : tempo.cuts.data();
                if (next != tempo.cuts.data() + tempo.cuts.size())
                    nextBoundary = std::min(nextBoundary, static_cast<double>(next->sample));
            }
        }
        previous = sample;
        const bool adjacent = clickWasPlaying_ && sample > 0 && clickLastSample_ == sample - 1;
        const bool atBoundary = std::abs(static_cast<double>(sample) - boundary) <= 1.01;
        // A meter hand-back can change the preceding beat between clicks.
        // Only an actual boundary starts a new voice.
        if (atBoundary && (!adjacent || beatTick != clickLastBeat_))
            triggerClick(accented, timing);
        const double click = nextClickSample(rate);
        if (clickEnvelope_ < 1e-12) clickEnvelope_ = 0;
        // Default Cue pair until the separate Cue Out routing (N23) is built.
        for(std::int32_t c=0;c<std::min<std::int32_t>(io.numOut,2);++c) {
            if(io.out && io.out[c])io.out[c][i]+=static_cast<float>(click);
            if(io.out64 && io.out64[c])io.out64[c][i]+=click;
        }
        clickLastSample_=sample;clickLastBeat_=beatTick;clickWasPlaying_=true;
    }
}

bool Session::setDeviceSidechainListen(std::int64_t deviceId, bool listen) {
    const auto* entry = entryFor(deviceId);
    auto* node = nodeFor(deviceId);
    if (!listen) {
        sidechainListen_.erase(deviceId);
        if (node) node->setSidechainListen(false);
        return true;
    }
    if (!entry || entry->retired || entry->parked || entry->placeholder || !node ||
        node->instance().sidechainInputChannels() <= 0)
        return false;
    const bool hasKey = std::any_of(model_.routing.begin(), model_.routing.end(), [&](const rows::Routing& r) {
        return r.enabled && r.kind == "sidechain" && r.dstKind == "device" && r.dstId == deviceId;
    });
    if (!hasKey) return false;
    sidechainListen_.insert(deviceId);
    node->setSidechainListen(true);
    return true;
}

bool Session::deviceSidechainListen(std::int64_t deviceId) const noexcept {
    return sidechainListen_.contains(deviceId);
}

void Session::release() {
    sidechainListen_.clear();
    ++runtimeEpoch_;
    if (launchAudioDriver_) {
        launchAudioDriver_->suspendSourceEdits();
        launchAudioDriver_->collectSourceEdit();
    }
    recording_->stop();
    midiInputCapture_->deviceStopped();
    resetMidiInput();
    clearMidiPreviewDevice();
    // A device stop cancels a pending lead-in, as a format change does in
    // prepare(): the recorder it was counting in for has just stopped, so a
    // same-format restart must not resume clicking and then start the
    // timeline with nothing recording. Nothing renders now; no race.
    if (transport_.countInRemaining() > 0)
        transport_.play(false);
    countInTail_ = false;
    clickCaptureEdgeCount_ = 0;
    clickEnvelope_ = 0;
    clickWasPlaying_ = false;
    // The device has stopped; nothing is rendering. Release the plugins so a
    // later `prepare` -- at the same format or not -- prepares them again
    // rather than finding ADR-0090 d5's guard satisfied on a released
    // instance. `live_` false is what defeats the no-op path above.
    live_ = false;
    cueMonitor_.release();
    mainLoudness_.requestReset();
    playbackRunning_.store(false, std::memory_order_release);
    if (Graph* g = graph_.currentGraph()) g->release();
}

}  // namespace adi::engine
