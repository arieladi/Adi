// SPDX-License-Identifier: AGPL-3.0-or-later
#include "session_schema_fixture.hpp"
#include "temp_directory.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/edit_rows.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/engine/launch_audio_runtime.hpp"
#include "adi/engine/launch_paged_audio.hpp"
#include "adi/engine/launch_warp_source.hpp"
#include "adi/engine/launcher.hpp"
#include "adi/engine/project_view.hpp"
#include "adi/engine/session.hpp"
#include "adi/gesture_presentation.hpp"
#include "adi/gesture_producers.hpp"
#include "adi/media/blake3.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/warp_commands.hpp"
#include "juce/device_core.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <semaphore>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

namespace adi::test {
unsigned sceneClockCallbackAllocations() noexcept;
}

namespace adi::engine {
struct TimedSceneOverlayTestAccess {
    static bool reuse(ClipPlayback& pending, const Node& donor) noexcept {
        return pending.reuseLaunchOverlay(donor);
    }
    static const LaunchWarpSource* leasedNative(const Session& session, std::int64_t track,
                                               std::int64_t clip, std::uint64_t run) noexcept {
        const auto* held = session.launchAudioDriver_->retainedFor(track,clip,run);
        return held ? held->source->pcm.warpPageReader() : nullptr;
    }
    struct ReaderWindow {
        LaunchWarpSource& reader;
        LaunchWarpSource::Window window;
        bool ready(std::int32_t frames) const noexcept {
            if (!reader.reserveCue(window,frames,{})) return false;
            reader.releaseCue();
            return true;
        }
    };
    static std::optional<ReaderWindow> leasedNativeWindow(Session& session,std::int64_t track,
                                                        std::int64_t clip,std::uint64_t run) {
        auto& driver=*session.launchAudioDriver_;
        const auto* held=driver.retainedFor(track,clip,run);
        auto* reader=held ? held->source->pcm.warpPageReader() : nullptr;
        const auto exact=driver.launcher_.nativePlacement(track,clip,run);
        if (!reader || !exact) return {};
        return ReaderWindow{*reader,{{exact.sourceOrigin,exact.first,exact.end},session.transport().position()}};
    }
    static std::optional<ReaderWindow> coolLeasedNativeWindow(Session& session,std::int64_t track,std::int64_t clip,
                                                          std::uint64_t run,std::int32_t frames) {
        auto& driver = *session.launchAudioDriver_;
        const auto* held = driver.retainedFor(track,clip,run);
        auto* reader = held ? held->source->pcm.warpPageReader() : nullptr;
        const auto exact = driver.launcher_.nativePlacement(track,clip,run);
        const auto sample = session.transport().position();
        const auto later = sample + 40000;
        if (!reader || !exact || later >= exact.end) return {};
        const WarpClipPlayer::Placement placement{exact.sourceOrigin,exact.first,exact.end};
        const ReaderWindow heldWindow{*reader,{placement,sample}};
        if (!heldWindow.ready(frames)) return {};
        // Request disjoint pages from the actual retained worker until its
        // bounded cache no longer contains the whole held source window.
        reader->begin(placement,later,static_cast<std::int32_t>(exact.end-later));
        reader->finish();
        const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(2);
        do {
            if (!heldWindow.ready(frames) && !reader->readErrors()) return heldWindow;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return {};
    }
    static const LaunchAudioProject* declaredBank(const Session& session,std::int64_t sample) noexcept {
        const auto* clock = dynamic_cast<const Session::TimingView*>(session.graph_.currentTransportState());
        return clock && clock->launchAudio ? clock->launchAudio->mediaAt(sample).get() : nullptr;
    }
    static const LaunchAudioClip* declaredClip(const Session& session, std::int64_t sample,
                                               std::int64_t clip) noexcept {
        const auto* bank = declaredBank(session,sample);
        return bank ? bank->clip(clip) : nullptr;
    }
    static const LaunchWarpSource* declaredNative(const Session& session, std::int64_t sample,
                                                 std::int64_t clip) noexcept {
        const auto* audio = declaredClip(session,sample,clip);
        return audio ? audio->warpPageReader() : nullptr;
    }
    static bool widthClockComparison(Precision from, Precision to) {
        Session::TimingView base({},48000);
        base.spec.precision = from;
        Session::TimingView candidate({},48000);
        candidate.spec.precision = to;
        const bool width = candidate.compatibleNativeClock(base,true);
        const bool positiveDelay = candidate.compatibleNativeClock(base,false);
        candidate.sampleRate = 96000;
        candidate.spec.sampleRate = 96000;
        const bool differentRate = candidate.compatibleNativeClock(base,true);
        candidate.sampleRate = 48000;
        candidate.spec.sampleRate = 48000;
        ++candidate.spec.maxFrames;
        const bool differentBlock = candidate.compatibleNativeClock(base,true);
        return width && !positiveDelay && !differentRate && !differentBlock;
    }
    static bool widthCapturedEarlierGeneration(const GraphTransportState* adopted,
                                                const GraphTransportState* rebuilt,
                                                const GraphTransportState* candidate,
                                                bool replacedSource) noexcept {
        const auto* old = dynamic_cast<const Session::TimingView*>(adopted);
        const auto* interim = dynamic_cast<const Session::TimingView*>(rebuilt);
        const auto* next = dynamic_cast<const Session::TimingView*>(candidate);
        return old && interim && next && old->launchSource &&
            next->launchSource == interim->launchSource &&
            (interim->launchSource != old->launchSource) == replacedSource &&
            old->tempoRevision == interim->tempoRevision && old->tempoRevision == next->tempoRevision &&
            old->gestureGeneration != interim->gestureGeneration &&
            next->mixerFormatSourceGeneration == old->gestureGeneration &&
            next->mixerFormatPendingGeneration == (replacedSource ? 0 : interim->gestureGeneration);
    }
    struct Pending {
        std::shared_ptr<const LaunchAudioProject> bank;
        std::int64_t sceneSample, cutTick, endSample;
        std::shared_ptr<const LaunchAudioProject> adoptedBank;
    };
    static Pending pending(const Session& session,std::int64_t sample,std::int64_t endTick,
                           TimedSceneLatency::Origin origin = TimedSceneLatency::Origin::LaunchOverlay) {
        const auto* state = dynamic_cast<const Session::TimingView*>(session.graph_.currentTransportState());
        if (!state || !state->launchAudio || !state->preparedScene || state->timedCutSample != sample ||
            state->timedCutLatency.origin != origin) return {};
        const auto* adopted = dynamic_cast<const Session::TimingView*>(session.graph_.adoptedTransportState());
        return {state->launchAudio->mediaAt(sample),state->sampleForTick(state->preparedScene->tick),
                state->tempoClock.secondsToTicks(static_cast<double>(sample)/state->sampleRate),
                state->sampleForTick(endTick),
                adopted && adopted->launchAudio ? adopted->launchAudio->mediaAt(sample - 1) : nullptr};
    }
};
}

namespace {
using namespace adi;
using namespace adi::engine;
namespace g = adi::gesture;

constexpr std::uint32_t rate = 48000;
constexpr std::int32_t blockFrames = 257;
constexpr auto bar = 4 * textproj::kPPQ;
constexpr std::int64_t prepareLead = 396;
struct Clock {
    std::int64_t cut = 96000;
    std::int32_t before = 120, after = 140;
    bool opensAtCut = false;
    std::int32_t rampEnd = 0;
    std::int64_t rampEndTick = bar;
    [[nodiscard]] std::int64_t prepareAt() const noexcept { return cut - prepareLead; }
    [[nodiscard]] std::int64_t crossingStart() const noexcept { return opensAtCut ? cut : prepareAt() + blockFrames; }
    [[nodiscard]] std::int32_t oldBpmAtCut() const noexcept { return rampEnd ? rampEnd : before; }
};
constexpr std::size_t mediaFrames = 240000;
constexpr std::int64_t durationNs = 4'000'000'000;
constexpr std::array<std::int64_t,4> clips{101,201,102,202};
constexpr std::array<std::int64_t,4> starts{2400,3600,4800,6000};
constexpr std::array<float,4> levels{0.109375f,0.234375f,-0.125f,-0.25f};
constexpr std::array<std::size_t,4> periods{251,241,257,239};
static_assert(prepareLead > blockFrames && prepareLead < 2 * blockFrames);
static_assert(durationNs / 1'000'000'000 * rate > 3 * ClipPlayback::readAheadFrames(rate));
static_assert(starts[2]+8000 < ClipPlayback::readAheadFrames(rate));
static_assert(starts[3]+6000 < ClipPlayback::readAheadFrames(rate));
static_assert(Clock{}.cut-blockFrames > 3 * ClipPlayback::readAheadFrames(rate));

void require(bool pass, const char* detail) {
    if (!pass) throw std::runtime_error(detail);
}

float signal(std::size_t clip, std::int64_t frame) {
    return levels[clip] + (static_cast<float>(static_cast<std::size_t>(frame) % periods[clip]) - 128.f) / 8192.f;
}

float rightSignal(std::size_t clip, std::int64_t frame) {
    return -0.5f * signal(clip,frame) + 0.03125f;
}

constexpr std::int32_t savedDelay = 2048;
constexpr std::array<float,2> dryImpulse{0.5f,-0.1875f};
constexpr std::array<float,2> overlayImpulse{0.375f,-0.125f};

void persistSlot(Store& store, const std::filesystem::path& directory, std::size_t index, bool stereo,
                 std::int64_t impulseFrame, bool nativeLast) {
    const auto id = clips[index];
    const bool legato = index >= 2;
    const auto track = static_cast<std::int64_t>((index + static_cast<std::size_t>(nativeLast)) % 2 + 1);
    const std::int64_t startNs = starts[index] * 1'000'000'000 / rate;
    const auto name = std::to_string(id) + ".wav";
    const auto path = directory / name;
    const std::uint16_t channels = stereo ? 2 : 1;
    std::vector<float> source(mediaFrames * channels);
    for (std::size_t frame = 0; frame < mediaFrames; ++frame) {
        source[frame * channels] = signal(index,static_cast<std::int64_t>(frame));
        if (stereo) source[frame * channels + 1] = rightSignal(index,static_cast<std::int64_t>(frame));
        if (index < 2 && static_cast<std::int64_t>(frame) == impulseFrame) {
            const auto& impulse = index == 0 ? overlayImpulse : dryImpulse;
            source[frame * channels] += impulse[0];
            if (stereo) source[frame * channels + 1] += impulse[1];
        }
    }
    {
        audio::WavWriter file(path,rate,channels,audio::WavFormat::Float32);
        file.write(source.data(),static_cast<std::uint32_t>(mediaFrames));
        file.close();
    }
    const auto digest = media::blake3File(path);
    require(static_cast<bool>(digest),"hash the raw Session source");
    auto& db = store.db();
    SQLite::Statement media(db,"INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames)"
                               " VALUES(?,?,?,'wav',48000,?,240000)");
    media.bind(1,id); media.bind(2,digest.hex); media.bind(3,name);
    media.bind(4,static_cast<int>(channels)); media.exec();
    SQLite::Statement where(db,"INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns,loop_enabled)"
                               " VALUES(?,?,'audio',1,0,?,0)");
    where.bind(1,id); where.bind(2,track); where.bind(3,durationNs); where.exec();
    SQLite::Statement raw(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled)"
                             " VALUES(?,?,240000,0)");
    raw.bind(1,id); raw.bind(2,id); raw.exec();
    SQLite::Statement pins(db,"INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(?,?,?)");
    pins.bind(1,id); pins.bind(2,startNs); pins.bind(3,startNs+durationNs); pins.exec();
    SQLite::Statement slot(db,"INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(?,?,?)");
    slot.bind(1,track); slot.bind(2,legato ? 20 : 10); slot.bind(3,id); slot.exec();
    SQLite::Statement launch(db,"INSERT INTO clip_launch(clip_id,legato,ram_mode,clip_fade,launch_quant)"
                                " VALUES(?,?,?,0,?)");
    launch.bind(1,id); launch.bind(2,legato ? 1 : 0); launch.bind(3,legato ? 0 : 1);
    launch.bind(4,legato ? 8 : 1); launch.exec();
}

enum class RawScenePeer { Start, Stop, NoStop };

std::unique_ptr<Store> persistedProject(const test::TempDirectory& folder, Clock clock, bool stereo = false,
                                       std::int32_t delay = 0, std::int64_t impulseFrame = -1, bool nativeLast = false,
                                       std::int64_t overlayImpulseFrame = -1, RawScenePeer peer = RawScenePeer::Start) {
    StoreError error{};
    const auto project = folder.path() / "song.adi";
    auto store = Store::createEmpty(project,error);
    require(static_cast<bool>(store),"create the Session project");
    test::applySessionSchema(store->db());
    store->db().exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Physical Legato Tempo Cut',48000);"
                     "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                     "(1,'audio','A',0),(2,'audio','B',1),(9,'master','Main',2);"
                     "INSERT INTO scenes(id,ord,tempo_bpm,tempo_enabled) VALUES(10,0,120,0),(20,1,140,1);");
    {
        SQLite::Statement scene(store->db(),"UPDATE scenes SET tempo_bpm=? WHERE id=20");
        scene.bind(1,clock.after); scene.exec();
        SQLite::Statement tempo(store->db(),"INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(?,?,?)");
        tempo.bind(1,0); tempo.bind(2,clock.before); tempo.bind(3,clock.rampEnd ? 1 : 0); tempo.exec();
        if (clock.rampEnd) {
            tempo.reset();
            tempo.bind(1,clock.rampEndTick); tempo.bind(2,clock.rampEnd); tempo.bind(3,0); tempo.exec();
        }
    }
    if (delay != 0) {
        SQLite::Statement early(store->db(),"INSERT INTO mixer_strip(track_id,delay_samples) VALUES(?,?)");
        early.bind(1,nativeLast ? 2 : 1);
        early.bind(2,-delay); early.exec();
    }
    const auto sourceCount = clips.size() - (peer != RawScenePeer::Start ? 1 : 0);
    for (std::size_t index = 0; index < sourceCount; ++index)
        persistSlot(*store,folder.path(),index,stereo,index == 0 ? overlayImpulseFrame : impulseFrame,nativeLast);
    if (peer != RawScenePeer::Start) {
        SQLite::Statement cell(store->db(),"INSERT INTO clip_slots(track_id,scene_id,has_stop) VALUES(2,20,?)");
        cell.bind(1,peer == RawScenePeer::Stop ? 1 : 0);
        cell.exec();
    }
    store.reset();
    store = Store::open(project,error);
    require(static_cast<bool>(store),"reopen the saved Session scenes and sources");
    return store;
}

void startSource(Store& store, const Session& session, std::size_t index) {
    OpRequest open;
    open.opType = "session.launchClip";
    open.payload = {{"track",index+1}, {"scene",10}, {"clip",clips[index]}, {"incarnation",session.launchIncarnation()}};
    require(OpJournal(store).commit(open).ok,"launch the saved preceding slot");
}

std::array<LaunchTrackStatus,2> trackStates(const Session& session) {
    std::array<LaunchTrackStatus,2> tracks{};
    LaunchStatusHeader header;
    require(session.readLaunchStatus(tracks,header) && header.trackCount == tracks.size() &&
            tracks[0].track == 1 && tracks[1].track == 2,"read both published Session tracks");
    return tracks;
}

struct Playback {
    Session& session;
    std::span<float> pcm;
    Clock clock;
    std::span<float> rightPcm{};
    std::array<LaunchTransition,8> transitions{};
    std::array<LaunchSceneTransition,4> scenes{};
    std::size_t transitionCount = 0, sceneCount = 0;
    std::int64_t first = 0;
    bool crossed = false;
    double openCrossingBpm = 0;
    std::binary_semaphore* pinned = nullptr;
    std::binary_semaphore* released = nullptr;
    std::binary_semaphore* receipt = nullptr;
    std::binary_semaphore* complete = nullptr;
    std::span<double> wideLeft{}, wideRight{};
    bool pacePaged = false;
    std::int32_t numOut = 2;
    std::int32_t sliceFrames = blockFrames;

    device::DeviceCore* core = nullptr;
    bool deviceRendered = false, deviceWroteWide = false;
    double* const* deviceWide = nullptr;
    Precision selectedWidth = Precision::Float32;
    std::int32_t selectedCapacity = 0;

    bool renderObserved(AudioIo& data, double* const* wide = nullptr) noexcept {
        const audio::CallbackScope callback;
        auto block = session.beginRender();
        selectedWidth = block.precision();
        selectedCapacity = block.maxFrames();
        if (wide && !wideLeft.empty() && block.precision() == Precision::Float64) data.out64 = wide;
        if (first == clock.crossingStart()) {
            openCrossingBpm = block.bpmAtTick(bar);
            if (pinned) {
                pinned->release();
                released->acquire();
            }
        }
        block.observeLaunchTransitions(this,[](void* opaque,const LaunchTransition& event,std::int64_t) noexcept {
            auto& self = *static_cast<Playback*>(opaque);
            if (self.transitionCount < self.transitions.size())
                self.transitions[self.transitionCount++] = event;
        });
        block.observeSceneLaunches(this,[](void* opaque,const LaunchSceneTransition& scene,std::int64_t) noexcept {
            auto& self = *static_cast<Playback*>(opaque);
            if (self.sceneCount < self.scenes.size())
                self.scenes[self.sceneCount++] = scene;
            if (self.receipt && self.sceneCount == 1) {
                self.receipt->release();
                self.complete->acquire();
            }
        });
        return block.process(data);
    }

    void through(std::int64_t end) {
        std::array<float,blockFrames> left{},right{},extraLeft{},extraRight{};
        float* out[]{left.data(),right.data(),extraLeft.data(),extraRight.data()};
        std::array<double,blockFrames> left64{},right64{},extraLeft64{},extraRight64{};
        double* out64[]{left64.data(),right64.data(),extraLeft64.data(),extraRight64.data()};
        while (first < end) {
            const auto frames = static_cast<std::int32_t>(std::min<std::int64_t>(end-first,sliceFrames));
            AudioIo data{out,nullptr,numOut,0,frames,first};
            if (numOut==4) {
                data.outputChannels.enabled = 0xf;
                std::fill_n(extraLeft.begin(),frames,2.0f);
                std::fill_n(extraRight.begin(),frames,-2.0f);
                std::fill_n(extraLeft64.begin(),frames,3.0);
                std::fill_n(extraRight64.begin(),frames,-3.0);
            }
            bool rendered;
            if (core) {
                deviceRendered = false;
                deviceWroteWide = false;
                deviceWide = out64;
                core->process(out,numOut,nullptr,0,frames,data.outputChannels);
                deviceWide = nullptr;
                if (deviceWroteWide) data.out64 = out64;
                rendered=deviceRendered;
            } else {
                rendered=renderObserved(data,out64);
            }
            require(rendered,"render the published Session callback");
            if (numOut==4) {
                const auto cleared = [frames](const auto& samples) {
                    return std::all_of(samples.begin(),samples.begin()+frames,[](double sample) { return sample==0; });
                };
                require(cleared(extraLeft) && cleared(extraRight) &&
                        (!data.out64 || (cleared(extraLeft64) && cleared(extraRight64))),
                        "the stereo graph clears both unused hardware outputs at the adopted width");
            }
            if (first <= clock.cut && first + frames > clock.cut)
                crossed = first == clock.crossingStart() && frames == blockFrames;
            std::copy_n(left.begin(),frames,pcm.begin()+first);
            if (!rightPcm.empty()) std::copy_n(right.begin(),frames,rightPcm.begin()+first);
            if (data.out64) {
                std::copy_n(left64.begin(),frames,wideLeft.begin()+first);
                std::copy_n(right64.begin(),frames,wideRight.begin()+first);
            }
            first += frames;
            if (pacePaged || first >= clock.prepareAt()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
};

struct SceneDeviceProbe final : BlockProcessor {
    explicit SceneDeviceProbe(Playback& engine) : playback(engine) {}
    void prepare(double sampleRate,std::int32_t maxFrames) override { playback.session.prepare(sampleRate,maxFrames); }
    void release() override { playback.session.release(); }
    void process(const AudioIo& io) noexcept override {
        auto block=io;
        playback.deviceRendered = io.streamTimeSamples==playback.first && playback.renderObserved(block,playback.deviceWide);
        playback.deviceWroteWide = block.out64 != nullptr;
    }
    static bool formatReady(const BlockProcessor& processor,double sampleRate,std::int32_t maxFrames) noexcept {
        return static_cast<const SceneDeviceProbe&>(processor).playback.session.deviceFormatReady(sampleRate,maxFrames);
    }
    Playback& playback;
};

g::Status attemptStructuralPreview(g::Coordinator& coordinator) {
    g::Spec spec;
    spec.strategy = g::Strategy::Structural;
    spec.label = "saved timing transaction Track Delay preview";
    auto opened = coordinator.begin(spec,g::scalarProducer({g::ScalarKind::TrackDelay,1}));
    if (!opened.status.ok()) return opened.status;
    const auto attempted = opened.session->update(std::make_unique<g::ScalarInput>(21.2));
    (void)opened.session->cancel();
    return attempted.status;
}

bool postOldSlot(Session& session, std::size_t index, std::int64_t track = 0) {
    LaunchRequest request;
    request.kind = LaunchRequestKind::SlotPress;
    request.incarnation = session.launchIncarnation();
    request.track = track ? track : static_cast<std::int64_t>(index + 1);
    request.scene = 10;
    request.clip = clips[index];
    return session.postLaunchGesture({&request,1});
}

bool submitScene(Session& session) {
    LaunchRequest request;
    request.kind = LaunchRequestKind::ScenePress;
    request.incarnation = session.launchIncarnation();
    request.scene = 20;
    return session.submitLaunchGesture({&request,1});
}

class TicketClock final : public GraphTransportState {
public:
    explicit TicketClock(std::int64_t sample) : sample_(sample) {}
    [[nodiscard]] const TransportInfo* beginBlock() const noexcept override { return &info_; }
    [[nodiscard]] std::int64_t timedAdoptionSample() const noexcept override { return sample_; }
    [[nodiscard]] bool mayPublishTimedAdoption() const noexcept override { return !receipt.load(); }
    std::atomic<bool> receipt{false};
private:
    std::int64_t sample_;
    TransportInfo info_{};
};

void exerciseTicketBeforeReceipt() {
    GraphHost host;
    rows::Model model;
    rows::Track main;
    main.id = 9;
    main.kind = "master";
    main.name = "Master";
    model.tracks.push_back(main);
    const auto original = std::make_shared<TicketClock>(-1);
    const auto staged = std::make_shared<TicketClock>(96000);
    const auto unrelated = std::make_shared<TicketClock>(-1);
    const auto publish = [&](const auto& timing) { return host.rebuild(model,{},rate,blockFrames,{},timing); };
    require(publish(original),"publish initial native GraphHost timing");
    {
        const auto prior = host.beginRender();
        require(prior.transportState() == original.get(),"announce the original native graph");
    }
    require(publish(staged),"publish the native timed offer");
    std::binary_semaphore committing(0), completed(0);
    bool selected = false, finishSucceeded = false;
    std::thread driver([&] {
        auto block = host.beginRender();
        const auto offer = block.pendingTimedCut();
        selected = block.transportState() == original.get() && offer && block.commitTimedCut(*offer,96000);
        committing.release();
        completed.acquire();
        staged->receipt.store(true);
        finishSucceeded = offer && block.completeTimedCut(*offer);
    });
    committing.acquire();
    const bool beforeReceipt = !staged->receipt.load();
    const bool cancelled = host.cancelTimedCut(*staged);
    const bool moved = publish(unrelated);
    const bool duplicate = publish(staged);
    completed.release();
    driver.join();
    require(selected && beforeReceipt && !cancelled && !moved && !duplicate && finishSucceeded,
            "CAS precedes receipt and blocks competing owner publication and cancellation until the cut completes");
    require(publish(staged),"the same completed timing can publish as an ordinary reuse");
    const auto after = host.beginRender();
    require(after.transportState() == staged.get() && !after.pendingTimedCut(),"reused timing has no second ticket");
    std::printf("Native ticket fence: commit selected, cancel and both publications refused before receipt, one-shot reuse admitted\n");
}

void checkRoundedCallbackClock(Session& session, const Clock& clock, double expected) {
    // Probe the same selected graph's native callback metadata, in a separate
    // driver handle at the exact cut sample. This leaves the persisted raw
    // graph free of test source nodes and avoids calling beginBlock twice in
    // the Scene's rendering slice.
    session.transport().locate(clock.cut);
    const auto block = session.beginRender();
    const auto* state = session.graph().renderedTransportState();
    require(state != nullptr,"pin the real Session transport state at the rounded cut");
    const auto* info = state->beginBlock();
    const auto device = info->devicePosition(info->deviceClockContext,clock.cut);
    std::printf("Rounded callback metadata at %lld: BPM %.0f, device BPM %.0f, expected %.0f\n",
                static_cast<long long>(clock.cut),info->bpm,device.bpm,expected);
    require(info->timelineSample == clock.cut && info->bpm == expected && device.bpm == expected,
            "callback and device clocks agree on the actual rounded cut sample");
}

void exercise(std::string_view mode) {
    const auto initialAllocations = test::sceneClockCallbackAllocations();
    const auto initialFileIo = audio::callbackFileIo.load();
    const bool structural = mode == "structural";
    const bool reuse = mode == "reuse";
    const bool roundedUp = mode == "round-up" || mode == "cold-up";
    const bool roundedDown = mode == "round-down" || mode == "cold-down";
    const bool fractional = roundedUp || roundedDown;
    const bool warm = mode != "cold" && mode != "cold-up" && mode != "cold-down" && !structural;
    const bool alternate = mode == "alternate";
    const bool opening = mode == "opening" || roundedDown;
    const bool fadedTarget = mode == "fade";
    auto clock = alternate ? Clock{115200,100,160} : roundedUp ? Clock{90709,127,143} :
        roundedDown ? Clock{89302,129,143} : Clock{};
    clock.opensAtCut = opening;
    const auto cut = clock.cut;
    const auto prepareAt = clock.prepareAt();
    const bool cancel = mode == "cancel";
    const bool supersede = mode == "supersede";
    const bool locate = mode == "locate";
    const bool competingStop = mode == "stop";
    const std::int64_t a = cut - 8000, bWarm = cut - 6000, bCold = blockFrames;
    const auto b = warm ? bWarm : bCold;
    const auto renderEnd = warm ? cut + 3 * blockFrames : cut + rate/2;
    test::TempDirectory folder{"physical_legato_tempo_cut",warm ? "warm" : "cold"};
    auto store = persistedProject(folder,clock,fractional);
    if (fadedTarget) store->db().exec("UPDATE clip_launch SET clip_fade=1 WHERE clip_id=202");
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(),"prepare the saved raw source pages");
    ProjectView view;
    std::shared_ptr<g::Coordinator> coordinator;
    if (structural) {
        view.refresh(*store);
        auto attached = g::Coordinator::attach(*store,std::make_shared<g::EnginePresentation>(view,session));
        require(attached.status.ok() && attached.value,"attach the real structural gesture coordinator");
        coordinator = std::move(attached.value);
    }
    session.transport().play();
    constexpr std::int64_t secondCut = 192000, secondEnd = secondCut + 3 * blockFrames;
    const bool reuseRounded = fractional && warm;
    const auto capacity = structural ? secondEnd : renderEnd + (reuse || reuseRounded ? blockFrames : 0);
    std::vector<float> pcm(static_cast<std::size_t>(capacity));
    std::vector<float> rightPcm(fractional ? static_cast<std::size_t>(capacity) : 0);
    Playback playback{session,pcm,clock,rightPcm};
    playback.through(std::min(a,b));
    startSource(*store,session,warm ? 0u : 1u);
    playback.through(std::max(a,b));
    startSource(*store,session,warm ? 1u : 0u);
    playback.through(prepareAt);
    const auto old = trackStates(session);
    require(old[0].clip == clips[0] && old[1].clip == clips[1] && old[0].run != 0 && old[1].run != 0 &&
            playback.transitionCount == 2 &&
            playback.transitions[0].sample == std::min(a,b) &&
            playback.transitions[1].sample == std::max(a,b),"both old clips start at the intended samples");

    {
        const auto projected = session.beginRender();
        const auto inverse = projected.tickAtSample(cut);
        require(projected.sampleAtTick(bar) == cut &&
                (roundedUp ? inverse > bar : roundedDown ? inverse < bar : inverse == bar),
                "the selected fixture has the intended inverse rounding at its canonical bar sample");
    }
    const bool staged = session.prepareSceneLaunch(*store,20,bar);
    const auto stageError = session.error();
    const auto checkPreviewRefusal = [&](const char* when) {
        const auto published = session.graph().stats().published;
        const auto status = attemptStructuralPreview(*coordinator);
        std::printf("Structural preview %s: accepted %d, %s\n",when,status.ok(),status.message.c_str());
        require(!status.ok() && status.message.find("resolve the outstanding timed graph cut") != std::string::npos &&
                session.graph().stats().published == published,"a real structural publication cannot replace the outstanding cut");
    };
    if (staged && structural) checkPreviewRefusal("while pending");
    const auto cancelScene = [&] {
        LaunchRequest request;
        request.kind = LaunchRequestKind::CancelScene;
        request.incarnation = session.launchIncarnation();
        request.scene = 20;
        return session.submitLaunchGesture({&request,1});
    };
    if (staged && cancel) require(cancelScene(),"ordinary owner cancel wins before the timed callback");
    if (staged && locate) session.transport().locate(prepareAt - 1);
    if (staged && competingStop) {
        playback.through(clock.crossingStart());
        OpRequest stop;
        stop.opType = "session.stopTrack";
        stop.payload = {{"track",2},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(stop).ok,"queue a real StopTrack onto the old clock's Bar grid");
    }
    const bool commits = mode == "warm" || alternate || reuse || mode == "opening" || reuseRounded;
    if (staged && supersede) {
        playback.through(clock.crossingStart());
        std::binary_semaphore pinned(0), released(0);
        playback.pinned = &pinned;
        playback.released = &released;
        std::exception_ptr driverFailure;
        std::thread driver([&] {
            try { playback.through(renderEnd); }
            catch (...) { driverFailure = std::current_exception(); }
        });
        if (!pinned.try_acquire_for(std::chrono::seconds(5))) {
            released.release();
            driver.join();
            if (driverFailure) std::rethrow_exception(driverFailure);
            throw std::runtime_error("the driver did not pin the crossing callback");
        }
        // The old physical callback is already pinned. An ordinary saved
        // edit replaces the staged Scene before that callback seals its cut.
        bool refreshed = false;
        try {
            store->db().exec("UPDATE tracks SET name='A revised' WHERE id=1");
            refreshed = session.refresh(*store);
        } catch (...) {
            released.release();
            driver.join();
            throw;
        }
        released.release();
        driver.join();
        playback.pinned = playback.released = nullptr;
        if (driverFailure) std::rethrow_exception(driverFailure);
        require(refreshed,"ordinary graph refresh supersedes a pending cut while the old callback is pinned");
    } else if (staged && reuse) {
        playback.through(clock.crossingStart());
        std::binary_semaphore receipt(0), complete(0);
        playback.receipt = &receipt;
        playback.complete = &complete;
        std::exception_ptr driverFailure;
        std::thread driver([&] {
            try { playback.through(renderEnd); }
            catch (...) { driverFailure = std::current_exception(); }
        });
        const bool received = receipt.try_acquire_for(std::chrono::seconds(5));
        bool deferredRefresh = false, deferredDevice = false, exchanged = false;
        try {
            if (received) {
                const auto published = session.graph().stats().published;
                deferredRefresh = !session.refresh(*store);
                deferredDevice = !session.devices().rebuildNow();
                exchanged = session.graph().stats().published != published;
            }
        } catch (...) {
            complete.release();
            driver.join();
            throw;
        }
        complete.release();
        driver.join();
        playback.receipt = playback.complete = nullptr;
        if (driverFailure) std::rethrow_exception(driverFailure);
        require(received && deferredRefresh && deferredDevice && !exchanged,
                "owner refresh and reused timing cannot publish until the driver finishes the accepted cut");
    } else {
        if (opening) playback.through(cut);
        playback.through(renderEnd);
    }
    const auto state = trackStates(session);
    const auto bpm = session.beginRender().bpmAtTick(bar);
    std::int64_t mismatch = -1;
    for (std::int64_t frame = 0; frame < renderEnd; ++frame) {
        const auto left = frame >= a ? signal(commits && frame >= cut ? 2u : 0u,
            frame - a + starts[commits && frame >= cut ? 2u : 0u]) : 0.0f;
        const auto right = frame >= b && (!competingStop || frame < cut) ? signal(commits && frame >= cut ? 3u : 1u,
            frame - b + starts[commits && frame >= cut ? 3u : 1u]) : 0.0f;
        if (pcm[static_cast<std::size_t>(frame)] != left + right) { mismatch = frame; break; }
        if (fractional) {
            const auto clipA = commits && frame >= cut ? 2u : 0u;
            const auto clipB = clipA + 1;
            const auto expectedA = frame >= a ? rightSignal(clipA,frame - a + starts[clipA]) : 0.0f;
            const auto expectedB = frame >= b ? rightSignal(clipB,frame - b + starts[clipB]) : 0.0f;
            if (rightPcm[static_cast<std::size_t>(frame)] != expectedA + expectedB) { mismatch = frame; break; }
        }
    }
    std::printf("Persisted tempo cut %s: staged %d, %zu slot edges, %zu scene receipts, BPM %.0f,"
                " expected cues %lld/%lld, first PCM mismatch %lld, allocs %u, file I/O %u\n",
                mode.data(),staged,playback.transitionCount,playback.sceneCount,bpm,
                static_cast<long long>(starts[2]+cut-a),static_cast<long long>(starts[3]+cut-b),
                static_cast<long long>(mismatch),test::sceneClockCallbackAllocations()-initialAllocations,
                audio::callbackFileIo.load()-initialFileIo);
    if (!staged) std::printf("Owner admission: %s\n",stageError.c_str());
    require(playback.crossed && playback.openCrossingBpm == clock.before,
            "a complete callback starts on the old clock and includes the exact Scene boundary");
    require(staged == !fadedTarget,"stage raw targets only when the timed scope admits them");
    if (commits) {
        require(playback.transitionCount == 4 && playback.transitions[2].track == 1 &&
                playback.transitions[3].track == 2 && playback.transitions[2].newClip == clips[2] &&
                playback.transitions[3].newClip == clips[3] && playback.transitions[2].sample == cut &&
                playback.transitions[3].sample == cut && state[0].clip == clips[2] && state[1].clip == clips[3] &&
                state[0].run != old[0].run && state[1].run != old[1].run,
                "both inherited clips start in order on the same exact sample");
        require(playback.sceneCount == 1 && playback.scenes[0].scene == 20 &&
                playback.scenes[0].sample == cut && playback.scenes[0].tick == bar &&
                playback.scenes[0].tempoBpm == clock.after && bpm == clock.after,
                "the Scene receipt, clock and two clip starts share the boundary");
    } else if (competingStop) {
        const auto& edge = playback.transitions[2];
        require(playback.transitionCount == 3 && playback.sceneCount == 0 && bpm == clock.before &&
                edge.track == 2 && edge.oldClip == old[1].clip && edge.oldRun == old[1].run &&
                edge.newClip == 0 && edge.sample == cut && edge.tick == bar &&
                state[0].clip == old[0].clip && state[0].run == old[0].run && state[1].clip == 0,
                "a competing StopTrack rejects the cut and stops B once on the old Bar while A keeps playing");
    } else {
        require(playback.transitionCount == 2 && playback.sceneCount == 0 && bpm == clock.before &&
                state[0].clip == old[0].clip && state[1].clip == old[1].clip &&
                state[0].run == old[0].run && state[1].run == old[1].run,
                "one rejected transaction leaves both old runs, the tempo and all receipts untouched");
    }
    if (structural) {
        checkPreviewRefusal("after driver rejection");
        bool intercepted = false;
        session.setSourcesFor([&](std::int64_t track) -> std::vector<Node*> {
            if (track == 1) {
                intercepted = true;
                throw std::runtime_error("force one ordinary source preparation refusal");
            }
            return {};
        });
        require(!submitScene(session) && intercepted,"a forced owner rollback build failure is observed by the Scene request");
        session.setSourcesFor({});
        checkPreviewRefusal("after failed rollback preparation");
        require(session.beginRender().bpmAtTick(bar) == 120,"the old driver clock survives failed owner restoration");
        constexpr std::int64_t restartA = 184000, restartB = 186000;
        playback.through(restartA);
        require(postOldSlot(session,0),"restart the first old raw clip without an owner refresh");
        if (!submitScene(session)) throw std::runtime_error("retry with the next valid Scene: " + session.error());
        playback.through(restartB);
        require(postOldSlot(session,1),"restart the second old raw clip without an owner refresh");
        playback.clock.cut = secondCut;
        playback.through(playback.clock.prepareAt());
        playback.through(secondEnd);
        {
            const auto next = session.beginRender();
            require(next.bpmAtTick(bar) == 120 && next.sampleAtTick(2 * bar) == secondCut &&
                    next.bpmAtTick(2 * bar) == 140,"the next scene uses the original clock's next 8q boundary");
        }
        require(playback.sceneCount == 1 && playback.scenes[0].sample == secondCut &&
                playback.scenes[0].tick == 2 * bar && playback.transitionCount == 6 &&
                playback.transitions[4].sample == secondCut && playback.transitions[5].sample == secondCut,
                "the retry emits one Scene receipt and two Starts at 192000");
        for (auto sample = restartB; sample < secondEnd; ++sample) {
            const auto which = sample < secondCut ? 0u : 2u;
            const auto expected = signal(which,sample - restartA + starts[which]) +
                signal(which + 1,sample - restartB + starts[which + 1]);
            require(pcm[static_cast<std::size_t>(sample)] == expected,"retry preserves exact old and new raw source phases");
        }
        std::printf("Structural retry: one Scene receipt at %lld, tick %lld, old first bar 120 BPM\n",
            static_cast<long long>(playback.scenes[0].sample),static_cast<long long>(playback.scenes[0].tick));
    } else if (reuse) {
        require(session.devices().rebuildNow(),"ordinary DeviceHost may reuse completed timing without arming another cut");
        playback.through(capacity);
        require(playback.sceneCount == 1 && playback.transitionCount == 4 && session.beginRender().bpmAtTick(bar) == 140,
                "the reused timing produces no duplicate receipt, no second cut and no tempo rollback");
        require(session.refresh(*store) && session.beginRender().bpmAtTick(bar) == 140,
                "ordinary refresh preserves the previously performed tempo after a device rebuild");
        for (auto sample = renderEnd; sample < capacity; ++sample) {
            const auto expected = signal(2,sample-a+starts[2]) + signal(3,sample-b+starts[3]);
            require(pcm[static_cast<std::size_t>(sample)] == expected,"post-receipt rebuild keeps exact PCM continuity");
        }
        std::printf("Receipt fence: refresh and device rebuild held through the suffix, completed timing rebuilt once at 140 BPM\n");
    } else if (reuseRounded) {
        require(session.devices().rebuildNow(),"the rounded cut's completed timing can publish as an ordinary rebuild");
        playback.through(capacity);
        require(playback.sceneCount == 1 && playback.transitionCount == 4,
                "the rounded cut retains its one-shot receipt after a DeviceHost rebuild");
        for (auto sample = renderEnd; sample < capacity; ++sample) {
            const auto at = static_cast<std::size_t>(sample);
            const auto frameA = sample - a + starts[2];
            const auto frameB = sample - b + starts[3];
            require(pcm[at] == signal(2,frameA) + signal(3,frameB) &&
                    rightPcm[at] == rightSignal(2,frameA) + rightSignal(3,frameB),
                    "the rounded cut keeps exact stereo PCM across its one-shot rebuild");
        }
    } else if (!commits) {
        require(session.refresh(*store),"ordinary owner refresh reconciles a failed or superseded cut");
        require(session.setExternalTempoAt(*store,125,6 * textproj::kPPQ),
                "the next ordinary tempo publication is no longer held by the failed scene");
        const auto control = session.beginRender();
        const auto expectedQuarterFive = static_cast<std::int64_t>(std::llround(5.0 * 60 * rate / clock.before));
        require(control.bpmAtTick(bar) == clock.before &&
                control.sampleAtTick(5 * textproj::kPPQ) == expectedQuarterFive && control.bpmAtTick(6 * textproj::kPPQ) == 125,
                "a new publication has the original prefix and its own tempo boundary");
    }
    require(mismatch == -1,"both source phases match the exact raw PCM across the boundary");
    if (fractional) checkRoundedCallbackClock(session,clock,commits ? clock.after : clock.before);
    require(store->db().execAndGet("SELECT bpm FROM tempo_map WHERE pos_ticks=0").getDouble() == clock.before &&
            session.problems().empty() && test::sceneClockCallbackAllocations() == initialAllocations &&
            audio::callbackFileIo.load() == initialFileIo,
            "the cut leaves saved tempo intact with no callback allocation or file reads");
}
void exerciseIdleSavedStart() {
    const Clock clock;
    constexpr auto sourceA = Clock{}.cut - 8000;
    constexpr auto end = Clock{}.cut + 3 * blockFrames;
    test::TempDirectory folder{"physical_legato_tempo_cut","idle"};
    auto store = persistedProject(folder,clock);
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    session.transport().play();
    std::vector<float> pcm(static_cast<std::size_t>(end));
    Playback playback{session,pcm,clock};
    const auto initialAllocations = test::sceneClockCallbackAllocations();
    const auto initialFileIo = audio::callbackFileIo.load();
    playback.through(sourceA);
    startSource(*store,session,0);
    playback.through(clock.prepareAt());
    const auto old = trackStates(session);
    require(old[0].clip == clips[0] && old[0].run != 0 && old[1].clip == 0 && old[1].run == 0,
            "A is running while B has no outgoing Session phase");
    require(session.prepareSceneLaunch(*store,20,bar),"stage the warm saved-Start cut");
    playback.through(end);
    const auto selected = trackStates(session);
    require(playback.crossed && playback.openCrossingBpm == clock.before &&
            playback.transitionCount == 3 && playback.sceneCount == 1 &&
            playback.scenes[0].sample == clock.cut && session.beginRender().bpmAtTick(bar) == clock.after &&
            playback.transitions[1].sample == clock.cut && playback.transitions[1].oldClip == clips[0] &&
            playback.transitions[1].newClip == clips[2] && selected[0].clip == clips[2] &&
            playback.transitions[2].sample == clock.cut && playback.transitions[2].oldClip == 0 &&
            playback.transitions[2].newClip == clips[3] && selected[1].clip == clips[3],
            "the inherited A and idle B starts share the selected cut and clock");
    for (auto sample = sourceA; sample < end; ++sample) {
        const bool switched = sample >= clock.cut;
        const auto clipA = switched ? 2u : 0u;
        const auto expected = signal(clipA,sample - sourceA + starts[clipA]) +
            (switched ? signal(3,sample - clock.cut + starts[3]) : 0.0f);
        require(pcm[static_cast<std::size_t>(sample)] == expected,
                "idle B uses exact saved Start with inherited A PCM");
    }
    require(test::sceneClockCallbackAllocations() == initialAllocations && audio::callbackFileIo.load() == initialFileIo,
            "saved-Start cut uses no driver allocation or file reads");
    std::printf("Idle raw Scene track starts at saved frame %lld, inherited track and clock switch at %lld\n",
                static_cast<long long>(starts[3]),static_cast<long long>(clock.cut));
}

void exerciseExpiredRenderHandle() {
    const Clock clock;
    test::TempDirectory folder{"physical_legato_tempo_cut","expired_handle"};
    auto store = persistedProject(folder,clock);
    Session session;
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    session.transport().play();
    std::vector<float> pcm(static_cast<std::size_t>(clock.cut));
    Playback driver{session,pcm,clock};
    driver.through(88000);
    startSource(*store,session,0);
    driver.through(90000);
    startSource(*store,session,1);
    driver.through(clock.prepareAt());
    require(session.prepareSceneLaunch(*store,20,bar),"stage a warm cut for callback expiry");
    driver.through(clock.crossingStart());

    struct Observer {
        Session& session;
        int count = 0;
        std::int64_t sample = -1;
    } observer{session};
    std::array<float,blockFrames> left{}, right{};
    float* outputs[]{left.data(),right.data()};
    AudioIo io{outputs,nullptr,2,0,blockFrames,clock.crossingStart()};
    bool rendered = false;
    {
        auto selected = session.beginRender();
        selected.observeSceneLaunches(&observer,[](void* state,const LaunchSceneTransition& edge,std::int64_t) noexcept {
            auto& context = *static_cast<Observer*>(state);
            ++context.count;
            context.sample = edge.sample;
            // A later driver handle expires the first, even when both select
            // the same publication. Deliberately do that after the receipt.
            const auto replacement = context.session.beginRender();
            (void)replacement;
        });
        rendered = selected.process(io);
    }
    require(!rendered && observer.count == 1 && observer.sample == clock.cut,
            "fault injection expires the accepted suffix handle after its one receipt");
    const bool rebuilt = session.devices().rebuildNow();
    std::printf("Expired driver handle after accepted cut: rendered %d, one receipt, device rebuild %d\n",rendered,rebuilt);
    require(rebuilt && session.refresh(*store),"an expired accepted slice does not strand ordinary owner publication");
    io.streamTimeSamples += io.frames;
    {
        auto following = session.beginRender();
        following.observeSceneLaunches(&observer,[](void* state,const LaunchSceneTransition&,std::int64_t) noexcept {
            ++static_cast<Observer*>(state)->count;
        });
        require(following.bpmAtTick(bar) == 140 && following.process(io) && observer.count == 1,
                "the next valid render preserves the selected tempo without another Scene receipt");
    }
}
enum class NativeCut { Warm, ColdNative, ColdRaw, TiedStop, TiedBack, IdleRaw, FullWindowGuard, MismatchedNativeWarp };
enum class FractionalProbe { None, NaturalEnd, ExplicitStop, ReplaceAndStop, TiedNativeStop, WarpEdit, PrecisionEnd, PrecisionStop, ReblockEnd, ReblockStop, ReblockCold, ReblockColdResume, WidthReblockEnd, WidthReblockStop, WidthReblockCold, WidthReblockLarger,
    WarmShrinkPlay, WarmShrinkLocate, WarmShrinkCancel, WarmShrinkStop, WarmShrinkTrackStop, WarmShrinkCountIn };

constexpr bool warmShrinkProbe(FractionalProbe probe) noexcept {
    return probe >= FractionalProbe::WarmShrinkPlay && probe <= FractionalProbe::WarmShrinkCountIn;
}

constexpr std::int64_t fractionalEnd = 250052;
constexpr auto nativePrecisionPause = 2 * blockFrames;
constexpr auto nativeReblockFrames = 127;
constexpr std::int64_t widthReblockColdHold = 116240;
constexpr std::int64_t retainedStop = 171268, replacementStart = 191408;
constexpr std::int64_t rampFractionalEnd = 248243, completedRampFractionalEnd = 247394;

double rampEndFrame(Clock clock) {
    const auto rise = static_cast<double>(clock.rampEnd-clock.before);
    const auto quarters = static_cast<double>(clock.rampEndTick)/textproj::kPPQ;
    return quarters*60*rate*std::log1p(rise/clock.before)/rise;
}

double rampBarFrame(Clock clock) {
    return rampEndFrame(clock)+static_cast<double>(bar-clock.rampEndTick)*60*rate/
        (clock.rampEnd*static_cast<double>(textproj::kPPQ));
}

double rampOldTickAt(Clock clock, double frame) {
    const auto endFrame = rampEndFrame(clock);
    const auto endTick = static_cast<double>(clock.rampEndTick);
    if (frame >= endFrame) return endTick+(frame-endFrame)*clock.rampEnd*textproj::kPPQ/(60.0*rate);
    const auto rise = static_cast<double>(clock.rampEnd-clock.before);
    const auto quarters = endTick/textproj::kPPQ;
    return endTick*clock.before/rise*std::expm1(rise*frame/(quarters*60*rate));
}

double rampOldFrameAt(Clock clock, double tick) {
    const auto endTick = static_cast<double>(clock.rampEndTick);
    if (tick >= endTick) return rampEndFrame(clock)+(tick-endTick)*60*rate/
        (clock.rampEnd*static_cast<double>(textproj::kPPQ));
    const auto rise = static_cast<double>(clock.rampEnd-clock.before);
    const auto quarters = endTick/textproj::kPPQ;
    return quarters*60*rate*std::log1p(rise*tick/(clock.before*endTick))/rise;
}

double rampPerformedFrameAt(Clock clock, double tick) {
    if (tick < static_cast<double>(bar)) return rampOldFrameAt(clock,tick);
    return rampBarFrame(clock)+(tick-static_cast<double>(bar))*60*rate/
        (clock.after*static_cast<double>(textproj::kPPQ));
}

struct NativeCutPcm {
    std::vector<float> left, right;
    std::int64_t oldInverse = 0, selectedInverse = 0, oldCue = 0, nativeCue = 0, prefixCue = 0;
    std::int64_t oldNativeStart = -1, oldNativeLaunchTick = -1, nativeStop = -1;
    std::vector<double> left64{}, right64{};
};

void verifyNativeCutWindow(const Store& store, Clock clock, std::int64_t savedStart,
                           std::int64_t cue, bool cold, std::optional<double> phase = {}, bool savedRawStop = false) {
    TempoMap clockMap;
    clockMap.events = {{0,static_cast<double>(clock.before),0},{bar,static_cast<double>(clock.after),0}};
    if (clock.rampEnd) {
        auto& prefix = clockMap.events.front();
        prefix.curve = 1;
        if (clock.rampEndTick == bar)
            prefix.rampSpan = TempoRampSpan{0,bar,static_cast<double>(clock.before),static_cast<double>(clock.rampEnd)};
        else
            clockMap.events.insert(clockMap.events.begin()+1,
                {clock.rampEndTick,static_cast<double>(clock.rampEnd),0});
    }
    const auto project = readClipProject(store,rows::readModel(store),true);
    std::vector<std::string> problems;
    const auto bank = prepareStoredLaunchProject(*project,clockMap,rate,2,blockFrames,1,problems,
        kSessionResidentPcmBudget,static_cast<double>(clock.after),{},{},true);
    require(bank && problems.empty(),"prepare an independent candidate bank for the saved native aperture");
    if (!savedRawStop) {
        const auto* raw = bank->clip(clips[3]);
        auto* rawPages = raw ? raw->pageReader() : nullptr;
        require(rawPages && rawPages->reserveCue(clips[3],starts[3]+8000,blockFrames,false,false),
                "the paired raw action has a warm inherited aperture");
        rawPages->releaseCue(clips[3]);
    }
    const auto* pcm = bank->clip(clips[2]);
    auto* pages = pcm ? pcm->warpPageReader() : nullptr;
    require(pages && !pages->wholeSourceFitsPageCache(),"the saved target uses a genuinely bounded native pager");
    const auto ready = [&](const WarpClipPlayer::Placement& placement) {
        if (!pages->reserveCue({placement,placement.firstFrame},blockFrames,{})) return false;
        pages->releaseCue();
        return true;
    };
    const auto source = static_cast<double>(savedStart);
    const auto primed = pages->player().launchAt(source,source);
    const WarpArrangementClock clockAtCut(clockMap,rate);
    const auto performed = phase ? pages->player().launchAt(clockAtCut.tickAtFrame(static_cast<double>(clock.cut)),*phase)
                                 : pages->player().launchAt(static_cast<double>(bar),static_cast<double>(cue));
    require(primed && performed && performed.firstFrame == clock.cut && ready(primed),
            "only the owner pre-cut Start aperture is required to be primed");
    require(ready(performed) != cold,
            "the performed aperture independently witnesses the required warm or missing native page");
}

std::int64_t compensatedTrack(const RealizedGraph&);

NativeCutPcm renderNativeCut(NativeCut mode, bool reference, bool savedRawStop, Clock clock = {},
                             std::optional<std::int64_t> idleNativeFrame = {}, bool mixerCompensated = false,
                             FractionalProbe fractional = FractionalProbe::None,
                             Precision targetWidth = Precision::Float64,bool skipPausedCallback = false) {
    const bool fractionalRun = fractional != FractionalProbe::None;
    const bool warmShrink = warmShrinkProbe(fractional);
    const bool noPausedCallback = warmShrink && skipPausedCallback;
    const bool validPlay = fractional == FractionalProbe::WarmShrinkPlay;
    const auto reblockFrames = warmShrink ? 193 : nativeReblockFrames;
    const bool replacePath = fractional == FractionalProbe::ReplaceAndStop;
    const bool combinedCold = fractional == FractionalProbe::WidthReblockCold;
    const bool combinedLarge = fractional == FractionalProbe::WidthReblockLarger;
    const bool combined = fractional == FractionalProbe::WidthReblockEnd || fractional == FractionalProbe::WidthReblockStop ||
        combinedCold || combinedLarge;
    const bool widthChange = combined || fractional == FractionalProbe::PrecisionEnd || fractional == FractionalProbe::PrecisionStop;
    const bool coldResume = fractional == FractionalProbe::ReblockColdResume;
    const bool coldReblock = fractional == FractionalProbe::ReblockCold || coldResume;
    const bool reblock = combined || coldReblock || warmShrink ||
        fractional == FractionalProbe::ReblockEnd || fractional == FractionalProbe::ReblockStop;
    const auto pauseFrames = warmShrink ? (noPausedCallback ? 0 : blockFrames) :
        coldResume ? blockFrames+reblockFrames : nativePrecisionPause;
    const bool formatChange = widthChange || reblock;
    const auto sourceWidth = widthChange && targetWidth == Precision::Float32 ? Precision::Float64 : Precision::Float32;
    const auto adoptedPrecision = reblock && !combined ? sourceWidth : targetWidth;
    const bool explicitStop = replacePath || fractional == FractionalProbe::ExplicitStop ||
        fractional == FractionalProbe::PrecisionStop || fractional == FractionalProbe::ReblockStop ||
        fractional == FractionalProbe::WidthReblockStop || validPlay;
    const bool tiedNativeStop = fractional == FractionalProbe::TiedNativeStop;
    const bool warpEdit = fractional == FractionalProbe::WarpEdit;
    const bool idleNative = idleNativeFrame.has_value();
    const auto rawTrack = std::int64_t{idleNative ? 1 : 2};
    const auto nativeTrack = std::int64_t{idleNative ? 2 : 1};
    const auto savedNativeTick = idleNativeFrame.value_or(0) * textproj::kPPQ / (rate/2);
    const auto readRoles = [&](const Session& session) {
        auto rows = trackStates(session);
        if (idleNative) std::swap(rows[0],rows[1]);
        return rows;
    };
    const bool coldNative = mode == NativeCut::ColdNative;
    const bool coldRaw = mode == NativeCut::ColdRaw;
    const bool back = mode == NativeCut::TiedBack;
    const bool idleRaw = mode == NativeCut::IdleRaw;
    const bool stopped = mode == NativeCut::TiedStop || back;
    const bool guard = mode == NativeCut::FullWindowGuard;
    const bool rejectsActiveNative = mixerCompensated && !idleNative;
    const bool changesClock = mode == NativeCut::Warm && !rejectsActiveNative;
    clock.opensAtCut |= stopped || (idleNative && (!mixerCompensated || coldNative));
    const auto delay = mixerCompensated ? savedDelay : 0;
    constexpr auto impulseFrame = starts[1] + 8000 - 39;
    const auto end = clock.cut + delay + 3 * blockFrames;
    const bool completedRamp = clock.rampEnd && clock.rampEndTick < bar;
    const auto naturalEnd = completedRamp ? completedRampFractionalEnd : clock.rampEnd ? rampFractionalEnd : fractionalEnd;
    const auto stopSample = clock.rampEnd ? std::llround(rampPerformedFrameAt(clock,2.0*bar)) : retainedStop;
    const auto replacementSample = clock.rampEnd ?
        std::llround(rampPerformedFrameAt(clock,2.0*bar+textproj::kPPQ)) : replacementStart;
    const auto final = fractionalRun && changesClock
        ? (replacePath ? replacementSample : explicitStop ? stopSample : naturalEnd)+blockFrames +
            (formatChange ? pauseFrames : 0) : end;
    const auto warmNativeStart = clock.cut - 2000;
    const auto offerScene = !reference || changesClock;
    test::TempDirectory folder{"mixed_exact_native_cut",reference ? "reference" : "paged"};
    auto store = persistedProject(folder,clock,true,delay,mixerCompensated ? impulseFrame : -1,idleNative);
    {
        auto& db = store->db();
        SQLite::Transaction write(db);
        db.exec("DELETE FROM clip_playback_details WHERE clip_id IN (101,102)");
        const auto markers = audio::writeWarpMap(std::array<WarpMarker,2>{{{0,0},{mediaFrames,10 * textproj::kPPQ}}},
                                                  static_cast<std::uint32_t>(mediaFrames));
        require(static_cast<bool>(markers),"serialize exact native markers for both stored slots");
        SQLite::Statement length(db,"UPDATE clips SET time_base=0,pos_ns=NULL,length_ns=NULL,pos_ticks=0,"
                                    "length_ticks=? WHERE id IN (101,102)");
        length.bind(1,8 * textproj::kPPQ);
        length.exec();
        SQLite::Statement warp(db,"UPDATE audio_clips SET warp_enabled=1,warp_mode='re-pitch',warp_markers=?"
                                  " WHERE clip_id IN (101,102)");
        warp.bind(1,markers.bytes.data(),static_cast<int>(markers.bytes.size()));
        warp.exec();
        if (mode == NativeCut::MismatchedNativeWarp) {
            const auto mismatched = audio::writeWarpMap(std::array<WarpMarker,2>{{{0,0},{mediaFrames,11 * textproj::kPPQ}}},
                                                        static_cast<std::uint32_t>(mediaFrames));
            require(static_cast<bool>(mismatched),"serialize a different target Warp slope");
            SQLite::Statement change(db,"UPDATE audio_clips SET warp_markers=? WHERE clip_id=102");
            change.bind(1,mismatched.bytes.data(),static_cast<int>(mismatched.bytes.size()));
            change.exec();
        }
        if (idleNative) {
            SQLite::Statement start(db,"UPDATE clips SET content_offset_ticks=? WHERE id=102");
            start.bind(1,savedNativeTick);
            start.exec();
        }
        if (reference && changesClock) db.exec("UPDATE clip_launch SET ram_mode=1 WHERE clip_id=102");
        if (savedRawStop) {
            db.exec("UPDATE clip_slots SET clip_id=NULL,has_stop=1 WHERE track_id=2 AND scene_id=20;"
                    "DELETE FROM clips WHERE id=202;");
            if (!reference || !changesClock) db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=201");
        } else if ((reference && changesClock) || guard) {
            db.exec("UPDATE clip_launch SET ram_mode=1 WHERE clip_id=202");
        }
        write.commit();
    }
    store.reset();
    StoreError storeError{};
    store = Store::open(folder.path() / "song.adi",storeError);
    require(static_cast<bool>(store),"reopen the two-track raw and native Warp Scene");
    struct AdjacentPageGate {
        std::atomic_bool entered{false}, released{false};
        void unblock() noexcept {
            released.store(true,std::memory_order_release);
            released.notify_all();
        }
    } adjacent;
    ClipPlayback::RequestSnapshotProbeForTest pageProbe{&adjacent,nullptr,nullptr,
        [](void* context,std::int64_t,std::int64_t page) noexcept {
            if (page != 4) return;
            auto& gate=*static_cast<AdjacentPageGate*>(context);
            gate.entered.store(true,std::memory_order_release);
            gate.released.wait(false,std::memory_order_acquire);
        },nullptr};
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames,sourceWidth})) throw std::runtime_error(session.error());
    require(session.problems().empty(),"load both physical and native stored sources");
    require(session.graph().currentGraph()->latencySamples() == delay &&
            (!mixerCompensated || compensatedTrack(*session.graph().current()) == rawTrack),
            "the original graph assigns compensation only to the raw track");
    session.transport().play();
    NativeCutPcm pcm{std::vector<float>(static_cast<std::size_t>(final)),std::vector<float>(static_cast<std::size_t>(final))};
    Playback playback{session,pcm.left,clock,pcm.right};
    device::DeviceCore core;
    SceneDeviceProbe probe(playback);
    struct CloseCore {
        device::DeviceCore& core;
        ~CloseCore() { if (core.isOpen()) core.close(); }
    } cleanup{core};
    if (combined || warmShrink) {
        playback.core=&core;
        require(core.open(probe,rate,blockFrames,blockFrames,SceneDeviceProbe::formatReady).opened &&
                session.deviceFormatReady(rate,blockFrames),"open actual DeviceCore on the old 257-frame graph");
    }
    if (combined || (widthChange && targetWidth == Precision::Float64)) {
        pcm.left64.resize(static_cast<std::size_t>(final),-2);
        pcm.right64.resize(static_cast<std::size_t>(final),-2);
        playback.wideLeft = pcm.left64;
        playback.wideRight = pcm.right64;
    }
    const auto initialAllocations = test::sceneClockCallbackAllocations();
    const auto initialFileIo = audio::callbackFileIo.load();
    if ((coldNative && !idleNative) || coldRaw) {
        playback.through(blockFrames);
        require(postOldSlot(session,coldNative ? 0u : 1u),
                "start the cold target's outgoing run far beyond its initial raw window");
    }
    if (!coldRaw && !idleRaw) {
        playback.through(clock.cut - 8000);
        require(postOldSlot(session,1,rawTrack),"start the pinned raw run with a warm inherited cue");
    }
    if (!coldNative && !idleNative) {
        playback.through(warmNativeStart);
        require(postOldSlot(session,0),"start the native run shortly before the future exact cue");
    }
    playback.through(clock.prepareAt());
    const auto old = readRoles(session);
    require(idleNative ? old[0].clip == 0 && old[0].run == 0 : old[0].clip == clips[0] && old[0].run != 0,
            "the native track has the expected run state at the offer");
    require(idleRaw ? old[1].clip == 0 && old[1].run == 0 : old[1].clip == clips[1] && old[1].run != 0,
            "the raw track has the expected driver-run identity");
    const auto started = idleRaw || idleNative ? 1u : 2u;
    require(playback.transitionCount == started && playback.sceneCount == 0,
            "only manual starts occurred before preparing the mixed Scene");

    {
        const auto projected = session.beginRender();
        require(projected.sampleAtTick(bar) == clock.cut,"the old clock projects the authored event to the cut");
        pcm.oldInverse = projected.tickAtSample(clock.cut);
        pcm.oldCue = idleNative ? savedNativeTick : pcm.oldInverse - projected.tickAtSample(warmNativeStart);
    }
    if (!reference && ((idleNative && (changesClock || coldNative)) || rejectsActiveNative))
        verifyNativeCutWindow(*store,clock,savedNativeTick,pcm.oldCue,coldNative);
    if (fractionalRun) {
        const auto edges = std::span(playback.transitions).first(playback.transitionCount);
        const auto launch = std::ranges::find(edges,clips[0],&LaunchTransition::newClip);
        require(launch != edges.end() && launch->sample >= 0,"the original native launch sample is audited");
        pcm.oldNativeStart = launch->sample;
        pcm.oldNativeLaunchTick = launch->tick;
        if (!reference) {
            const auto phase = clock.rampEnd ?
                rampOldTickAt(clock,static_cast<double>(clock.cut))-static_cast<double>(launch->tick) :
                static_cast<double>(clock.cut-launch->sample)*clock.before*textproj::kPPQ/(60.0*rate);
            verifyNativeCutWindow(*store,clock,0,0,coldNative,phase,savedRawStop);
        }
    }

    const auto oldHistory = session.graph().stats().historyCarried;
    if (offerScene) {
        const auto admitted = session.prepareSceneLaunch(*store,20,bar);
        if (guard) {
            const auto reason = completedRamp ? "fixed-tempo source audio" : "warm source pages";
            require(!admitted && session.error().find(reason) != std::string::npos,
                    "ordinary mixed Scene rejects a native cue without its complete warm window");
        } else if (!admitted) {
            throw std::runtime_error(std::string(reference ? "resident oracle refused by owner: "
                                                           : "scoped mixed native cut refused by owner: ") + session.error());
        }
        if (mixerCompensated) {
            require(session.graph().currentGraph()->latencySamples() == delay &&
                    compensatedTrack(*session.graph().current()) == rawTrack,
                    "the staged graph leaves compensation on the exact same dry route");
        }
    }
    if (clock.opensAtCut) {
        playback.through(clock.cut);
        pcm.prefixCue = readRoles(session)[0].sourceTick;
    }
    if (stopped) {
        if (back) {
            LaunchRequest request;
            request.kind = LaunchRequestKind::BackToArrangement;
            request.incarnation = session.launchIncarnation();
            request.track = rawTrack;
            require(session.postLaunchGesture({&request,1}),"queue independent Back on the exact old Bar");
        } else {
            OpRequest stop;
            stop.opType = "session.stopTrack";
            stop.payload = {{"track",tiedNativeStop ? nativeTrack : rawTrack},{"incarnation",session.launchIncarnation()}};
            require(OpJournal(*store).commit(stop).ok,"queue the independent track Stop on the exact old Bar");
        }
    }
    playback.through(end);
    const auto after = readRoles(session);
    {
        const auto selected = session.beginRender();
        require(selected.sampleAtTick(bar) == clock.cut,"the rendered clock projects the same authored cut sample");
        pcm.selectedInverse = selected.tickAtSample(clock.cut);
    }
    require(playback.crossed && session.beginRender().bpmAtTick(bar) == (changesClock ? clock.after : clock.oldBpmAtCut()) &&
            playback.sceneCount == (changesClock ? 1u : 0u) &&
            playback.transitionCount == started + (changesClock ? 2u : stopped ? 1u : 0u),
            rejectsActiveNative ? "an active native run refuses the compensated Scene before changing the clock"
                                : "native PCM, raw action, scene receipt and tempo resolve in one driver decision");
    if (!reference)
        require(playback.openCrossingBpm == clock.oldBpmAtCut(),"the outer callback opens on the old published clock");
    require(session.graph().currentGraph()->latencySamples() == delay && session.graph().renderedLatency() == delay,
            "published and selected graphs keep the exact compensation");
    if (mixerCompensated && !reference) {
        const auto carried = session.graph().stats().historyCarried - oldHistory;
        require(carried == (changesClock ? 2 : 0),
                "the dry and silent MIDI history transfers only if the cut commits");
        if (idleNative && coldNative) {
            const auto impulseAt = static_cast<std::size_t>(clock.cut - 39 + delay);
            require(pcm.left[impulseAt] == signal(1,impulseFrame) + dryImpulse[0] &&
                    pcm.right[impulseAt] == rightSignal(1,impulseFrame) + dryImpulse[1],
                    "the cold native cut preserves the delayed stereo impulse");
        }
    }
    if (changesClock) {
        const auto& native = playback.transitions[started + (idleNative ? 1u : 0u)];
        const auto& raw = playback.transitions[started + (idleNative ? 0u : 1u)];
        pcm.nativeCue = native.sourceTick;
        const auto expected = reference && !idleNative ? pcm.oldCue + pcm.selectedInverse - pcm.oldInverse : pcm.oldCue;
        require(playback.scenes[0].sample == clock.cut && playback.scenes[0].tick == bar &&
                playback.scenes[0].tempoBpm == clock.after && native.sample == clock.cut && raw.sample == clock.cut &&
                native.tick == bar && raw.tick == bar &&
                native.track == nativeTrack && raw.track == rawTrack && native.oldClip == old[0].clip &&
                native.oldRun == old[0].run && native.newClip == clips[2] && native.sourceTick == expected &&
                (idleNative || !clock.opensAtCut || pcm.nativeCue == pcm.prefixCue) &&
                raw.oldRun == old[1].run && raw.newClip == (savedRawStop ? 0 : clips[3]) &&
                after[0].clip == clips[2] && after[0].run != old[0].run,
                "both saved actions use the old run identities at the exact inherited cut");
        if (savedRawStop) {
            require(raw.track == 2 && raw.tick == bar && raw.oldClip == clips[1] && raw.newRun == 0 &&
                    !raw.arrangement && raw.oldPhysicalSourceAnchorFrame == starts[1] && raw.oldFramesSinceSourceAnchor == 8000 &&
                    after[1].clip == 0 && after[1].run == 0,
                    "the saved Stop closes the original raw cursor without opening a new run");
        } else {
            require(after[1].clip == clips[3] && after[1].run != old[1].run &&
                    raw.oldPhysicalSourceAnchorFrame == starts[1] && raw.oldFramesSinceSourceAnchor == 8000,
                    "the raw replacement inherits the exact sample count from the old source anchor");
        }
    } else if (tiedNativeStop) {
        const auto& edge = playback.transitions[started];
        require(edge.track == nativeTrack && edge.oldRun == old[0].run && edge.newClip == 0 &&
                edge.sample == clock.cut && edge.tick == bar && !edge.arrangement && after[0].clip == 0 &&
                after[1].clip == old[1].clip && after[1].run == old[1].run,
                "the exact tied native Stop retires the old run without acquiring a replacement");
    } else {
        require(after[0].clip == old[0].clip && after[0].run == old[0].run,
                "refusal preserves the original native track state");
        if (stopped) {
            const auto& edge = playback.transitions[started];
            const auto manualTick = back ? pcm.oldInverse : bar;
            require(edge.track == rawTrack && edge.oldRun == old[1].run && edge.newClip == 0 &&
                    edge.sample == clock.cut && edge.tick == manualTick && edge.arrangement == back &&
                    after[1].clip == 0 && after[1].run == 0,
                    "the independent Stop or Back executes exactly once with the old clock");
        } else {
            require(after[1].clip == old[1].clip && after[1].run == old[1].run,
                    "a refused native cue preserves the raw track state");
        }
    }
    if (formatChange && changesClock) {
        require(savedRawStop,"use the saved paired raw Stop to isolate the native source");
        // This hold puts the aperture's head in page 3 and its tail in page 4.
        const auto holdAt = fractional == FractionalProbe::WarmShrinkTrackStop ? stopSample :
            combinedCold ? widthReblockColdHold : clock.cut + 23000;
        const auto run = after[0].run;
        const auto leased = [&] { return TimedSceneOverlayTestAccess::leasedNative(session,nativeTrack,clips[2],run); };
        require(leased(),"the real fractional scene owns its original paged native reader");
        playback.through(holdAt);
        require(session.beginRender().precision() == sourceWidth,
                "the original fractional run is on the expected source-width graph");
        const auto* originalReader = leased();
        const auto held = readRoles(session)[0];
        require(originalReader && held.run == run && held.remainingSamples == naturalEnd-holdAt &&
                originalReader->underrunSamples() == 0 && !originalReader->readErrors(),
                "settle the independent fractional read aperture before changing format");
        session.transport().play(false);
        if (!noPausedCallback) {
            playback.through(holdAt+blockFrames);
        } else {
            std::array<LaunchTrackStatus,2> last{};
            LaunchStatusHeader status;
            require(session.readLaunchStatus(last,status) && status.transportPlaying && status.endSample == holdAt &&
                    core.streamTime() == holdAt && playback.first == holdAt,
                    "the last completed Session callback is genuinely rolling at the exact paused coordinate");
        }
        const auto revision = session.transport().revision();
        const auto swaps = session.graph().stats().swaps;
        if (reblock) {
            const auto* oldGraph = session.graph().current();
            const auto* oldTiming = session.graph().adoptedTransportState();
            const auto* historicalBank = TimedSceneOverlayTestAccess::declaredBank(session,clock.cut-1);
            require(historicalBank && historicalBank->clip(clips[0]) &&
                    historicalBank != TimedSceneOverlayTestAccess::declaredBank(session,holdAt),
                    "the retained historical Scene bank carries the source before the cut");
            const auto coldWindow = coldReblock ? TimedSceneOverlayTestAccess::coolLeasedNativeWindow(
                session,nativeTrack,clips[2],run,reblockFrames) : std::nullopt;
            require(!coldReblock || coldWindow,"the actual retained reader lacks a page for its new-size held window");
            if (combined) {
                const auto waitFor = [](auto predicate,const char* error) {
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
                    while (!predicate()) {
                        require(std::chrono::steady_clock::now()<deadline,error);
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                };
                const auto heldWindow = TimedSceneOverlayTestAccess::leasedNativeWindow(
                    session,nativeTrack,clips[2],run);
                require(heldWindow && heldWindow->ready(reblockFrames),
                        "the original retained reader starts with the real 127-frame aperture resident");
                struct UnblockPage {
                    AdjacentPageGate& gate;
                    LaunchWarpSource* source = nullptr;
                    ~UnblockPage() {
                        if (source) ClipPlayback::setWarpRequestSnapshotProbeForTest(*source,nullptr);
                        gate.unblock();
                    }
                } unpark{adjacent};
                if (combinedCold) {
                    auto tail = *heldWindow;
                    tail.window.first += 5*reblockFrames;
                    require(tail.ready(1),"the actual adjacent source page starts resident");
                    require(TimedSceneOverlayTestAccess::coolLeasedNativeWindow(
                            session,nativeTrack,clips[2],run,reblockFrames).has_value(),
                            "evict actual pages from the retained reader with a disjoint request");
                    waitFor([&] {return !tail.ready(1);},"evict actual native page 4");
                    unpark.source=&heldWindow->reader;
                    ClipPlayback::setWarpRequestSnapshotProbeForTest(*unpark.source,&pageProbe);
                    heldWindow->reader.prefetch(heldWindow->window,{},1);
                    waitFor([&] { return adjacent.entered.load(std::memory_order_acquire); },
                            "the old worker reaches the cold page 4 request");
                    require(heldWindow->ready(1) && !heldWindow->ready(reblockFrames),
                            "the actual first frame is warm while the complete 127 demand is cold");
                }
                require(session.setPrecision(targetWidth),"publish the target width on the owner between callbacks");
                const auto* widthCandidate=session.graph().currentTransportState();
                require(widthCandidate!=oldTiming && session.graph().adoptedTransportState()==oldTiming &&
                        session.graph().stats().swaps==swaps && core.streamTime()==holdAt+blockFrames,
                        "the intermediate width publication has never driven a physical callback");
                const auto capacity = combinedLarge ? 513 : reblockFrames;
                const auto changed=core.changeBlockSize(rate,128,capacity);
                require(changed.opened && changed.granted==capacity && changed.sizeMismatch() &&
                        core.granted()==capacity && core.streamTime()==holdAt+blockFrames,
                        "DeviceCore records its actual new grant without advancing the clock");
                if (combinedLarge) {
                    const auto beforeStream=core.streamTime();
                    std::array<float,513> left{},right{};
                    left.fill(1);
                    right.fill(-1);
                    float* data[]{left.data(),right.data()};
                    playback.deviceRendered=false;
                    core.process(data,2,nullptr,0,513);
                    require(!session.deviceFormatReady(rate,capacity) && !playback.deviceRendered &&
                            std::ranges::all_of(left,[](float sample){return sample==0;}) &&
                            std::ranges::all_of(right,[](float sample){return sample==0;}) &&
                            session.graph().adoptedTransportState()==oldTiming && session.graph().stats().swaps==swaps &&
                            session.transport().position()==holdAt && leased()==originalReader &&
                            core.streamTime()==beforeStream+capacity && core.oversizeRefusals()==0,
                            "the larger incompatible grant mutes the complete physical callback and holds the old reader and timeline");
                    std::printf("larger combined grant %d rejected before dispatch at old timeline %lld, physical stream %lld\n",
                                capacity,static_cast<long long>(holdAt),static_cast<long long>(core.streamTime()));
                    return pcm;
                }
                require(session.deviceFormatReady(rate,capacity) &&
                        session.graph().currentTransportState()!=widthCandidate &&
                        session.graph().adoptedTransportState()==oldTiming,
                        "the final width plus size publication waits against the actual old path");
                playback.sliceFrames=reblockFrames;
                if (combinedCold) {
                    const auto first=playback.first;
                    auto position=static_cast<std::size_t>(first);
                    pcm.left[position]=1;
                    pcm.right[position]=-1;
                    playback.through(first+1);
                    require(playback.selectedWidth==sourceWidth && playback.selectedCapacity==blockFrames &&
                            session.graph().adoptedTransportState()==oldTiming && session.graph().stats().swaps==swaps &&
                            core.streamTime()==first+1 && session.transport().position()==holdAt && leased()==originalReader &&
                            pcm.left[position]==0 && pcm.right[position]==0 &&
                            (sourceWidth==Precision::Float64 ? (pcm.left64[position]==0 && pcm.right64[position]==0) :
                                (pcm.left64[position]==-2 && pcm.right64[position]==-2)) &&
                            heldWindow->ready(1) && !heldWindow->ready(reblockFrames),
                            "one warm physical frame cannot admit the cold full graph and renders the original paused width");
                    adjacent.unblock();
                    waitFor([&] {return heldWindow->ready(reblockFrames);},
                            "the original worker fills all 127 source frames after release");
                    std::printf("cold full 127 native window refused on a warm one-frame callback at %lld; old Float%u/257 rendered\n",
                                static_cast<long long>(first),static_cast<unsigned>(sourceWidth));
                }
            } else if (warmShrink) {
                const auto window = TimedSceneOverlayTestAccess::leasedNativeWindow(session,nativeTrack,clips[2],run);
                require(window && window->ready(reblockFrames),"prove the exact old retained source window is already warm");
                const auto granted = core.changeBlockSize(rate,128,reblockFrames);
                require(granted.opened && granted.granted == reblockFrames && granted.sizeMismatch() &&
                        session.deviceFormatReady(rate,reblockFrames) && session.graph().adoptedTransportState() == oldTiming &&
                        session.graph().stats().swaps == swaps && core.streamTime() == holdAt+pauseFrames &&
                        session.transport().position() == holdAt && session.transport().revision() == revision,
                        "the real smaller DeviceCore grant publishes while the original run and clock are held");
                if (fractional == FractionalProbe::WarmShrinkLocate) session.transport().locate(holdAt);
                if (fractional == FractionalProbe::WarmShrinkTrackStop) {
                    LaunchRequest stop;
                    stop.kind = LaunchRequestKind::StopTrack;
                    stop.track = nativeTrack;
                    stop.incarnation = session.launchIncarnation();
                    require(session.postLaunchGesture({&stop,1}),"queue a Stop on the old run at its exact held Bar");
                }
                if (fractional == FractionalProbe::WarmShrinkCancel || fractional == FractionalProbe::WarmShrinkStop) {
                    session.transport().play();
                    session.transport().play(false);
                }
                if (fractional == FractionalProbe::WarmShrinkCountIn) session.transport().countIn(0);
                else if (fractional != FractionalProbe::WarmShrinkStop) session.transport().play();
                if (validPlay) {
                    std::array<float,194> left{},right{};
                    left.fill(1);
                    right.fill(-1);
                    float* data[]{left.data(),right.data()};
                    playback.deviceRendered = false;
                    core.process(data,2,nullptr,0,reblockFrames+1);
                    require(!playback.deviceRendered && core.oversizeRefusals() == 1 &&
                            std::ranges::all_of(left,[](float value) {return value == 0.F;}) &&
                            std::ranges::all_of(right,[](float value) {return value == 0.F;}) &&
                            core.streamTime() == holdAt+pauseFrames && session.transport().position() == holdAt &&
                            session.graph().adoptedTransportState() == oldTiming && session.graph().stats().swaps == swaps &&
                            leased() == originalReader,
                            "the over-grant physical callback is muted before any processor or native lease change");
                }
            } else {
                session.prepare(rate,reblockFrames);
            }
            if (session.graph().current() == oldGraph)
                throw std::runtime_error("paused reblock could not publish: " + session.error());
            require(TimedSceneOverlayTestAccess::declaredBank(session,clock.cut-1) == historicalBank,
                    "the new graph keeps the original bank for the clock before the Scene");
            playback.sliceFrames = reblockFrames;
            if (coldWindow) {
                playback.through(holdAt+blockFrames+reblockFrames);
                require(session.graph().adoptedTransportState() == oldTiming &&
                        session.graph().stats().swaps == swaps && leased() == originalReader &&
                        session.transport().position() == holdAt,
                        "the old graph serves 127 paused frames and keeps the original reader while the aperture is cold");
                const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(2);
                while (!coldWindow->ready(reblockFrames)) {
                    require(std::chrono::steady_clock::now() < deadline,"the worker fills the exact requested aperture");
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                std::printf("Cold native reblock waited on the real old aperture at %lld before %s\n",
                            static_cast<long long>(holdAt),coldResume ? "Play" : "adopting paused");
            }
        } else {
            require(session.refresh(*store) && session.setPrecision(targetWidth),
                    "supersede the ordinary refresh with the same-clock graph at the other width");
        }
        const auto* freshReader = TimedSceneOverlayTestAccess::declaredNative(session,holdAt,clips[2]);
        require(freshReader && freshReader != originalReader,
                "the newly published bank has a different native pager at the same geometry");
        playback.through(holdAt+pauseFrames);
        const auto firstResumedFrames = coldResume || warmShrink ? reblockFrames : 0;
        if (coldResume || warmShrink) {
            if (coldResume) session.transport().play();
            playback.through(holdAt+pauseFrames+firstResumedFrames);
            if (warmShrink) {
                const auto index = static_cast<std::size_t>(holdAt+pauseFrames);
                std::printf("warm shrink probe %d, paused callback %d: held %lld, width %u/%d, old reader %d, PCM %.9g / %.9g, physical stream %lld\n",
                            static_cast<int>(fractional),!noPausedCallback,static_cast<long long>(holdAt),
                            static_cast<unsigned>(playback.selectedWidth),playback.selectedCapacity,leased() == originalReader,
                            static_cast<double>(pcm.left[index]),static_cast<double>(pcm.right[index]),
                            static_cast<long long>(core.streamTime()));
                if (!validPlay) {
                    require(session.graph().stats().swaps == swaps+1 && playback.selectedCapacity == reblockFrames &&
                            !leased() && session.transport().playing() == (fractional != FractionalProbe::WarmShrinkStop),
                            "an intervening transport command gains no exact paused native carry");
                    const bool trackStop = fractional == FractionalProbe::WarmShrinkTrackStop;
                    if (trackStop || fractional == FractionalProbe::WarmShrinkStop) {
                        const auto silentAfter = [index,reblockFrames](const auto& channel) {
                            return std::all_of(channel.begin()+static_cast<std::ptrdiff_t>(index),
                                channel.begin()+static_cast<std::ptrdiff_t>(index)+reblockFrames,
                                [](float value) {return value == 0.F;});
                        };
                        require(silentAfter(pcm.left) && silentAfter(pcm.right) &&
                                session.transport().position() == holdAt + (trackStop ? reblockFrames : 0),
                                "an intervening Stop clears the entire physical grant at its exact clock");
                    }
                    if (trackStop) {
                        const auto& stop = playback.transitions[started+2];
                        require(playback.transitionCount == started+3 && stop.track == nativeTrack &&
                                stop.sample == holdAt && stop.oldRun == run && stop.newClip == 0 && !readRoles(session)[0].run,
                                "the queued Stop wins once at the actual old-run boundary without reopening the source");
                    }
                    return pcm;
                }
            }
            require(session.graph().stats().swaps == swaps+1 && leased() == originalReader,
                    "the first callback after Play completes the reblock with the actual old reader");
        }
        const auto adoptedWidth = playback.selectedWidth;
        const auto adoptedLatency = session.graph().renderedLatency();
        const auto adoptedFrames = playback.selectedCapacity;
        if (combined)
            std::printf("combined after actual adoption Float%u/%d, zero PDC %d, original reader %d, physical stream %lld\n",
                        static_cast<unsigned>(adoptedWidth),adoptedFrames,adoptedLatency,leased()==originalReader,
                        static_cast<long long>(core.streamTime()));
        const auto afterWidth = readRoles(session)[0];
        require(adoptedWidth == adoptedPrecision && adoptedLatency == 0 &&
                adoptedFrames == (reblock ? reblockFrames : blockFrames) &&
                session.graph().stats().swaps == swaps+1 &&
                session.transport().playing() == (coldResume || validPlay) &&
                session.transport().position() == holdAt+firstResumedFrames &&
                session.transport().revision() == revision+static_cast<unsigned>(coldResume || validPlay) && afterWidth.run == run &&
                ((coldResume || validPlay) ? afterWidth.sourceTick > held.sourceTick : afterWidth.sourceTick == held.sourceTick) &&
                afterWidth.remainingSamples == held.remainingSamples-firstResumedFrames,
                "adopt exactly one zero-delay graph at the new format and continue the same musical state");
        const auto silent = [&](const auto& samples) {
            const auto adoptedFirst=holdAt+(noPausedCallback ? 0 : blockFrames)+static_cast<int>(combinedCold);
            return std::all_of(samples.begin()+adoptedFirst,samples.begin()+holdAt+pauseFrames,
                               [](double value) { return value == 0; });
        };
        require(adoptedPrecision == Precision::Float64 ? silent(pcm.left64) && silent(pcm.right64)
                                                  : silent(pcm.left) && silent(pcm.right),
                "the newly adopted paused block clears both channels");
        (void)session.graph().collect();
        const auto beforeResume = leased() == originalReader;
        session.transport().play();
        playback.through(holdAt+pauseFrames+blockFrames);
        const auto afterResume = leased() == originalReader;
        const auto endAt = explicitStop ? stopSample : naturalEnd;
        if (explicitStop) {
            LaunchRequest stop;
            stop.kind = LaunchRequestKind::StopTrack;
            stop.track = nativeTrack;
            stop.incarnation = session.launchIncarnation();
            require(session.postLaunchGesture({&stop,1}),"schedule a terminal Stop for the same native run");
        }
        playback.through(endAt+pauseFrames-1);
        const auto beforeStop = readRoles(session)[0];
        const auto leasedToLast = leased() == originalReader;
        const auto noUnderrun = leasedToLast && leased()->underrunSamples() == 0 && !leased()->readErrors();
        playback.through(final);
        const auto stoppedRun = readRoles(session)[0];
        const auto& stop = playback.transitions[started+2];
        pcm.nativeStop = stop.sample;
        std::printf("Native Float%u/%d frames %s at %lld: original reader after collect/resume/last %d/%d/%d, "
                    "held run %llu, stop %lld expected %lld, underrun-free %d\n",
                    static_cast<unsigned>(adoptedPrecision),adoptedFrames,explicitStop ? "Stop" : "End",
                    static_cast<long long>(holdAt),beforeResume,afterResume,leasedToLast,
                    static_cast<unsigned long long>(run),static_cast<long long>(pcm.nativeStop),
                    static_cast<long long>(endAt),noUnderrun);
        require(beforeResume && afterResume && leasedToLast && noUnderrun && beforeStop.run == run &&
                (explicitStop || beforeStop.remainingSamples == 1) &&
                playback.sceneCount == 1 && playback.transitionCount == started+3 && stop.track == nativeTrack &&
                stop.oldRun == run && stop.newClip == 0 && pcm.nativeStop == endAt && stoppedRun.clip == 0 && !leased(),
                "the actual reader and exact run survive the format change, then stop once without callback misses");
    }
    if (fractionalRun && changesClock && !formatChange) {
        const auto oldPath = folder.path() / "held-102.wav";
        if (replacePath) {
            const auto savedPath = folder.path() / "102.wav";
            std::filesystem::rename(savedPath,oldPath);
            std::vector<float> newPcm(mediaFrames*2);
            for (std::size_t frame = 0; frame < mediaFrames; ++frame) {
                newPcm[2*frame] = .375f;
                newPcm[2*frame+1] = -.25f;
            }
            audio::WavWriter swapped(savedPath,rate,2,audio::WavFormat::Float32);
            swapped.write(newPcm.data(),static_cast<std::uint32_t>(mediaFrames));
            swapped.close();
        }
        if (warpEdit) {
            const auto readBounds = [&] {
                const auto saved = rows::readModel(*store);
                const auto slot = std::ranges::find(saved.slotClips,clips[2],&rows::Clip::id);
                require(slot != saved.slotClips.end(),"read the active slot bounds from disk");
                return std::tuple{slot->contentOffsetTicks,slot->lengthTicks,slot->endMarkerTicks};
            };
            const auto beforeEdit = readBounds();
            audio::AutoWarpOptions options;
            options.sourceBpm = 132;
            const auto edited = clip_edit::prepareWarpFromHere(*store,clips[2],0,{},options,rate);
            if (!edited.ok) throw std::runtime_error(edited.error);
            const auto committed = clip_edit::commitPrepared(*store,edited);
            if (!committed.ok) throw std::runtime_error(committed.error);
            const auto saved = rows::readModel(*store);
            const auto changed = std::ranges::find(saved.audioClips,clips[2],&rows::AudioClip::clipId);
            require(changed != saved.audioClips.end() && changed->warpMarkers && readBounds() == beforeEdit,
                    "the public saved Warp edit leaves both audible slot bounds intact");
            const auto markers = audio::readWarpMap(*changed->warpMarkers,mediaFrames);
            require(markers && markers.markers.size() == 2 && markers.markers.back() == WarpMarker{mediaFrames,11*textproj::kPPQ},
                    "Warp From Here edits the actual two-marker slope without changing source extent");
        }
        require(session.refresh(*store),"ordinary publication refreshes the selected graph at the performed clock");
        playback.through(clock.cut+23000);
        const auto afterFirstRefresh = readRoles(session);
        require(afterFirstRefresh[0].run == after[0].run,"first benign refresh retains the native run identity");
        const auto* firstRefresh = session.graph().adoptedTransportState();
        require(session.refresh(*store),"republish a second graph without changing the open native run");
        playback.through(clock.cut+23000+blockFrames);
        require(session.graph().adoptedTransportState() != firstRefresh && readRoles(session)[0].run == after[0].run,
                "second adopted graph still uses the same retained native run");
        (void)session.graph().collect();
        const auto countOriginalHandles = [&]() -> std::size_t {
#if defined(__linux__)
            std::size_t count = 0;
            for (const auto& fd : std::filesystem::directory_iterator("/proc/self/fd")) {
                std::error_code error;
                const auto path = std::filesystem::read_symlink(fd.path(),error);
                if (!error && path == oldPath) ++count;
            }
            return count;
#else
            return 0;
#endif
        };
        const auto heldHandles = replacePath ? countOriginalHandles() : 0u;
        if (explicitStop) {
            const auto [stopFrame,nextQuarter] = [&] {
                const auto view = session.beginRender();
                return std::pair{view.sampleAtTick(2*bar),view.sampleAtTick(2*bar+textproj::kPPQ)};
            }();
            require(stopFrame == stopSample && nextQuarter == replacementSample,
                    "the refreshed graph retains the performed clock for Stop and next Start");
            LaunchRequest stop;
            stop.kind = LaunchRequestKind::StopTrack;
            stop.track = nativeTrack;
            stop.incarnation = session.launchIncarnation();
            require(session.postLaunchGesture({&stop,1}),"queue explicit Stop for the retained native run");
        }
        const auto runEnd = explicitStop ? stopSample : naturalEnd;
        playback.through(runEnd-(warpEdit ? 2 : 1));
        const auto beforeEnd = readRoles(session);
        require(beforeEnd[0].clip == clips[2] && beforeEnd[0].run == after[0].run &&
                playback.transitionCount == started+2 &&
                (explicitStop || warpEdit || beforeEnd[0].remainingSamples == 1),
                "the exact source continues through the published refresh to its final sample");
        if (explicitStop) {
            playback.through(runEnd);
            const auto* beforeStopGraph = session.graph().adoptedTransportState();
            require(session.refresh(*store),"publish a benign refresh opening on the exact scheduled Stop");
            playback.through(runEnd+1);
            require(session.graph().adoptedTransportState() != beforeStopGraph,
                    "the normal graph adoption and terminal explicit Stop share one callback sample");
        }
        playback.through(replacePath ? runEnd+1 : final);
        const auto stoppedTrack = readRoles(session);
        const auto& stop = playback.transitions[started+2];
        pcm.nativeStop = stop.sample;
        require(playback.transitionCount == started+3 && playback.sceneCount == 1 &&
                (warpEdit || stop.sample == runEnd) && stop.track == nativeTrack && stop.oldClip == clips[2] &&
                stop.newClip == 0 && stop.oldRun == after[0].run && !stop.arrangement && stoppedTrack[0].clip == 0,
                "the retained native run stops exactly once, then releases its source lease");
        if (replacePath) {
            (void)session.graph().collect();
            const auto remainingHandles = countOriginalHandles();
#if defined(__linux__)
            require(heldHandles > remainingHandles,
                    "owner graph collection closes an original opened WAV after driver's explicit Stop");
#endif
            std::printf("Original WAV descriptors while retained %zu, after explicit Stop and owner collection %zu\n",
                        heldHandles,remainingHandles);
            LaunchRequest restart;
            restart.track = nativeTrack;
            restart.clip = clips[2];
            restart.scene = 20;
            restart.incarnation = session.launchIncarnation();
            require(session.postLaunchGesture({&restart,1}),"a fresh saved slot launch uses the current prepared bank");
            playback.through(final);
            const auto& startAgain = playback.transitions[started+3];
            const auto at = static_cast<std::size_t>(replacementSample+100);
            const auto rawAt = starts[3]+replacementSample+100-(clock.cut-8000);
            const auto nativeLeft = pcm.left[at]-(savedRawStop ? 0.f : signal(3,rawAt));
            const auto nativeRight = pcm.right[at]-(savedRawStop ? 0.f : rightSignal(3,rawAt));
            require(playback.transitionCount == started+4 && playback.sceneCount == 1 &&
                    startAgain.sample == replacementSample && startAgain.newClip == clips[2] &&
                    startAgain.newRun != after[0].run && nativeLeft > .3f && nativeRight < -.2f,
                    "the new run reads the same-path replacement while the old run heard its originally open WAV");
        }
    }
    require(test::sceneClockCallbackAllocations() == initialAllocations && audio::callbackFileIo.load() == initialFileIo,
            "the exact native handoff performs no callback allocation or file I/O");
    return pcm;
}

void exerciseNativeTimedCut() {
    (void)renderNativeCut(NativeCut::FullWindowGuard,false,false);
    constexpr std::array names{"warm","cold native","cold raw","tied Stop","tied Back","idle raw"};
    constexpr std::array rawStarts{NativeCut::Warm,NativeCut::ColdNative,NativeCut::ColdRaw,NativeCut::TiedStop};
    constexpr std::array rawStops{NativeCut::Warm,NativeCut::ColdNative,NativeCut::TiedStop,NativeCut::TiedBack,NativeCut::IdleRaw};
    for (const bool savedRawStop : {false,true}) {
        const auto cases = savedRawStop ? std::span<const NativeCut>(rawStops) : std::span<const NativeCut>(rawStarts);
        for (const auto mode : cases) {
            const auto reference = renderNativeCut(mode,true,savedRawStop);
            const auto actual = renderNativeCut(mode,false,savedRawStop);
            require(actual.left == reference.left && actual.right == reference.right,
                    "both channels match the exact resident reference or old-clock rollback");
            std::printf("Mixed native/raw timed Scene with raw %s, %s: exact stereo PCM and exact clock/receipt\n",
                        savedRawStop ? "Stop" : "Start",names[static_cast<std::size_t>(mode)]);
        }
    }
}

void exerciseRoundedNativeTimedCut(bool savedRawStop) {
    const auto* rawAction = savedRawStop ? "Stop" : "Start";
    constexpr Clock down{89302,129,143,true};
    const auto resident = renderNativeCut(NativeCut::Warm,true,savedRawStop,down);
    const auto paged = renderNativeCut(NativeCut::Warm,false,savedRawStop,down);
    require(paged.oldInverse < bar && paged.selectedInverse == paged.oldInverse &&
            paged.nativeCue == paged.oldCue && paged.nativeCue == resident.nativeCue &&
            paged.left == resident.left && paged.right == resident.right,
            "rounded-down native placement preserves the captured source phase and exact resident PCM");
    const auto oldDown = renderNativeCut(NativeCut::ColdNative,true,savedRawStop,down);
    const auto coldDown = renderNativeCut(NativeCut::ColdNative,false,savedRawStop,down);
    require(coldDown.left == oldDown.left && coldDown.right == oldDown.right,
            "a genuinely cold rounded-down cue preserves both old runs and PCM");
    std::printf("Rounded-down native plus raw %s: cue %lld ticks, shared inverse %lld ticks, exact stereo PCM\n",
                rawAction,static_cast<long long>(paged.nativeCue),static_cast<long long>(paged.oldInverse - bar));
    if (savedRawStop) {
        const auto oldIdle = renderNativeCut(NativeCut::IdleRaw,true,true,down);
        const auto idle = renderNativeCut(NativeCut::IdleRaw,false,true,down);
        require(idle.left == oldIdle.left && idle.right == oldIdle.right,
                "an idle raw track keeps its exact old-clock state and PCM");
        for (const auto mode : {NativeCut::TiedStop,NativeCut::TiedBack}) {
            const auto oldManual = renderNativeCut(mode,true,true,down);
            const auto manual = renderNativeCut(mode,false,true,down);
            require(manual.left == oldManual.left && manual.right == oldManual.right,
                    "the tied manual command preserves the exact old-clock PCM");
            std::printf("Rounded-down native plus saved raw Stop, tied %s: exact old-clock stereo PCM\n",
                        mode == NativeCut::TiedBack ? "Back" : "Stop");
        }
    }


}


void exerciseFractionalNativeRun(bool savedRawStop, FractionalProbe probe = FractionalProbe::NaturalEnd,
                                 Precision targetWidth = Precision::Float64,bool skipPausedCallback = false) {
    constexpr Clock up{90709,127,143,true};
    const auto actual = renderNativeCut(NativeCut::Warm,false,savedRawStop,up,{},false,probe,targetWidth,skipPausedCallback);
    const bool replacePath = probe == FractionalProbe::ReplaceAndStop;
    const bool warmShrink = warmShrinkProbe(probe);
    const bool validPlay = probe == FractionalProbe::WarmShrinkPlay;
    const bool combinedCold = probe == FractionalProbe::WidthReblockCold;
    const bool combinedLarge = probe == FractionalProbe::WidthReblockLarger;
    const bool widthChange = combinedCold || combinedLarge || probe == FractionalProbe::WidthReblockEnd ||
        probe == FractionalProbe::WidthReblockStop || probe == FractionalProbe::PrecisionEnd ||
        probe == FractionalProbe::PrecisionStop;
    const bool reblock = warmShrink || probe == FractionalProbe::ReblockEnd || probe == FractionalProbe::ReblockStop ||
        probe == FractionalProbe::ReblockCold || probe == FractionalProbe::ReblockColdResume;
    const auto pauseFrames = warmShrink ? (skipPausedCallback ? 0 : blockFrames) :
        probe == FractionalProbe::ReblockColdResume ? blockFrames+nativeReblockFrames : nativePrecisionPause;
    const bool explicitStop = replacePath || probe == FractionalProbe::ExplicitStop ||
        probe == FractionalProbe::PrecisionStop || probe == FractionalProbe::ReblockStop ||
        probe == FractionalProbe::WidthReblockStop || validPlay;
    const bool warpEdit = probe == FractionalProbe::WarpEdit;
    require(actual.oldNativeStart == up.cut-2000 && actual.nativeCue == 508508 &&
            actual.oldInverse == bar+86 && actual.selectedInverse == bar+96,
            "rounded-up adoption keeps the old native phase, authored cut and distinct clock inverses");

    if (combinedLarge || (warmShrink && !validPlay)) return;
    constexpr std::array markers{WarpMarker{0,0},WarpMarker{mediaFrames,10*textproj::kPPQ}};
    audio::WarpRenderPlan plan;
    plan.mode = audio::WarpMode::RePitch;
    plan.sourceFrames = mediaFrames;
    const audio::StreamingWarp kernel(plan,markers,rate,2);
    constexpr std::array editedMarkers{WarpMarker{0,0},WarpMarker{mediaFrames,11*textproj::kPPQ}};
    const audio::StreamingWarp editedKernel(plan,editedMarkers,rate,2);
    struct FixedClock { double phase,step; };
    constexpr FixedClock before{0,127.0*textproj::kPPQ/(60.0*rate)};
    constexpr FixedClock after{508508,143.0*textproj::kPPQ/(60.0*rate)};
    constexpr auto exactBarFrame = 4.0 * 60 * rate / 127;
    constexpr FixedClock afterEdit{after.phase+(up.cut-exactBarFrame)*after.step,after.step};
    constexpr auto editSample = up.cut + 3 * blockFrames;
    const auto warpClock = [](const FixedClock& state) noexcept -> audio::WarpStreamClock {
        return {&state,[](const void* opaque,double frame) noexcept {
            const auto& clock = *static_cast<const FixedClock*>(opaque);
            return clock.phase+clock.step*frame;
        },[](const void* opaque,double tick) noexcept {
            const auto& clock = *static_cast<const FixedClock*>(opaque);
            return (tick-clock.phase)/clock.step;
        }};
    };
    std::size_t nativeClip = 0;
    const audio::WarpStreamInput input{&nativeClip,[](void* opaque,std::int64_t frame,std::uint16_t channel) noexcept {
        const auto clip = *static_cast<const std::size_t*>(opaque);
        return channel == 0 ? signal(clip,frame) : rightSignal(clip,frame);
    }};
    const auto runEnd = explicitStop ? retainedStop : fractionalEnd-static_cast<int>(warpEdit);
    const auto verify = [&](std::int64_t first, std::int64_t end) {
        const auto rawStarted = up.cut-8000;
        for (auto frame = first; frame < end; ++frame) {
            const auto isBefore = frame < up.cut;
            nativeClip = isBefore ? 0u : 2u;
            const auto rawClip = isBefore ? 1u : 3u;
            std::array<float,2> expected{};
            const auto hasEdit = warpEdit && frame >= editSample;
            if (frame >= actual.oldNativeStart && frame < runEnd) {
                const auto& renderer = hasEdit ? editedKernel : kernel;
                require(renderer.renderFrame(frame-(isBefore ? actual.oldNativeStart : up.cut),
                    input,warpClock(isBefore ? before : hasEdit ? afterEdit : after),expected),
                    "independent Re-Pitch stride must be supported");
            }
            if (frame >= rawStarted && (isBefore || !savedRawStop)) {
                const auto frameAt = starts[rawClip]+frame-rawStarted;
                expected[0] += signal(rawClip,frameAt);
                expected[1] += rightSignal(rawClip,frameAt);
            }
            const auto index = static_cast<std::size_t>(frame);
            if (actual.left[index] != expected[0] || actual.right[index] != expected[1]) {
                std::printf("First oracle mismatch at %lld: real %.12g/%.12g, expected %.12g/%.12g\n",
                    static_cast<long long>(frame),static_cast<double>(actual.left[index]),
                    static_cast<double>(actual.right[index]),static_cast<double>(expected[0]),static_cast<double>(expected[1]));
                require(false,"persisted PCM must match independent stereo projection");
            }
        }
    };
    if (widthChange || reblock) {
        require(savedRawStop,"the independent reference has one stereo source after the Scene");
        const auto first = combinedCold ? widthReblockColdHold : up.cut+23000;
        std::size_t matched = 0;
        nativeClip = 2;
        for (auto frame = first; frame < runEnd+blockFrames; ++frame) {
            std::array<float,2> expected{};
            if (frame < runEnd)
                require(kernel.renderFrame(frame-up.cut,input,warpClock(after),expected),
                        "independent reference renders the fractional stereo source");
            const auto index = static_cast<std::size_t>(frame+pauseFrames);
            const auto matches = widthChange && targetWidth == Precision::Float64
                ? actual.left64[index] == static_cast<double>(expected[0]) &&
                    actual.right64[index] == static_cast<double>(expected[1])
                : actual.left[index] == expected[0] && actual.right[index] == expected[1];
            if (!matches)
                std::printf("combined/mode first native mismatch at logical %lld physical %zu\n",
                            static_cast<long long>(frame),index);
            require(matches,"every resumed stereo frame matches the independent source and terminal silence");
            ++matched;
        }
        std::printf("Native Float%u %s: %zu exact stereo frames including terminal silence\n",
                    static_cast<unsigned>(reblock ? Precision::Float32 : targetWidth),explicitStop ? "Stop" : "End",matched);
        return;
    }
    verify(up.cut-8000,up.cut+4*blockFrames);
    verify(up.cut+47500,up.cut+47512); // past original contents of the prewarmed page cache
    verify(runEnd-2,runEnd+2);
    if (warpEdit) {
        require(actual.nativeStop == runEnd,"the saved slope returns to the ordinary authored End projection");
        const auto sample = static_cast<std::size_t>(editSample);
        std::printf("Saved native Warp slope follows committed edit at %lld: stereo step %.9g/%.9g FS, "
                    "natural End %lld\n",static_cast<long long>(editSample),
            static_cast<double>(actual.left[sample])-actual.left[sample-1],
            static_cast<double>(actual.right[sample])-actual.right[sample-1],
            static_cast<long long>(actual.nativeStop));
        return;
    }
    std::printf("Rounded-up native + raw %s: exact old-reader stereo across %s and %s at %lld\n",
        savedRawStop ? "Stop" : "Start",replacePath ? "same-path replacement" : "no-edit refresh",
        explicitStop ? "same-sample refresh and explicit Stop" : "natural End",static_cast<long long>(runEnd));
    if (explicitStop) return;
    if (!savedRawStop) {
        const auto reference = renderNativeCut(NativeCut::TiedStop,true,false,up,{},false,FractionalProbe::TiedNativeStop);
        const auto held = renderNativeCut(NativeCut::TiedStop,false,false,up,{},false,FractionalProbe::TiedNativeStop);
        require(held.left == reference.left && held.right == reference.right,
                "the same-sample native Stop wins before any replacement source lease is acquired");
        std::printf("Rounded-up prepared cut, tied native Stop: exact old-clock stereo, no new run or receipt\n");
        const auto mismatched = NativeCut::MismatchedNativeWarp;
        const auto original = renderNativeCut(mismatched,true,false,up,{},false,FractionalProbe::NaturalEnd);
        const auto refused = renderNativeCut(mismatched,false,false,up,{},false,FractionalProbe::NaturalEnd);
        require(original.left == refused.left && original.right == refused.right,
                "a warmed target with a different Warp slope cannot inherit this exact source placement");
        std::printf("Rounded-up prepared cut, different native Warp slope: exact old-clock stereo\n");
    }

    for (const auto mode : {NativeCut::ColdNative,NativeCut::TiedStop,NativeCut::TiedBack}) {
        const auto reference = renderNativeCut(mode,true,savedRawStop,up,{},false,FractionalProbe::NaturalEnd);
        const auto held = renderNativeCut(mode,false,savedRawStop,up,{},false,FractionalProbe::NaturalEnd);
        require(held.left == reference.left && held.right == reference.right,
                "a cold target or tied command preserves exact old-clock stereo");
        std::printf("Rounded-up + raw %s %s: both tracks match old-clock stereo\n",
            savedRawStop ? "Stop" : "Start",mode == NativeCut::ColdNative ? "cold" :
                mode == NativeCut::TiedStop ? "tied Stop" : "tied Back");
    }
}

void exerciseRampedFractionalNativeRun(Clock clock, std::int64_t endSample) {
    const bool completedRamp = clock.rampEndTick < bar;
    const auto exactBarFrame = rampBarFrame(clock);
    require(exactBarFrame > static_cast<double>(clock.cut)-0.5 && exactBarFrame < static_cast<double>(clock.cut),
            "the integrated authored ramp places its Bar strictly in the rounded-up sample");
    if (completedRamp)
        require(rampEndFrame(clock) < static_cast<double>(clock.cut-8000),
                "the authored ramp ended before either outgoing run started");
    const auto actual = renderNativeCut(NativeCut::Warm,false,false,clock,{},false,FractionalProbe::NaturalEnd);
    const auto phase = rampOldTickAt(clock,static_cast<double>(clock.cut))-static_cast<double>(actual.oldNativeLaunchTick);
    const auto newFramesPerTick = 60.0*rate/(clock.after*static_cast<double>(textproj::kPPQ));
    const auto newOrigin = static_cast<double>(bar)+(static_cast<double>(clock.cut)-exactBarFrame)/newFramesPerTick-phase;
    const auto expectedEnd = std::llround(exactBarFrame+(newOrigin+static_cast<double>(bar))*newFramesPerTick);
    require(actual.oldNativeStart == clock.cut-2000 && actual.oldInverse > bar &&
            actual.selectedInverse != actual.oldInverse && phase != std::floor(phase) &&
            actual.nativeStop == expectedEnd && expectedEnd == endSample,
            "the performed rounded-up ramp cut preserves a fractional source phase and exact exclusive End");

    struct Projection { Clock clock; double origin; bool performed; };
    const auto warpClock = [](const Projection& state) noexcept -> audio::WarpStreamClock {
        return {&state,[](const void* opaque,double frame) noexcept {
            const auto& view = *static_cast<const Projection*>(opaque);
            const auto at = rampBarFrame(view.clock);
            const auto tick = view.performed && frame >= at
                ? static_cast<double>(bar)+(frame-at)*view.clock.after*textproj::kPPQ/(60.0*rate)
                : rampOldTickAt(view.clock,frame);
            return tick-view.origin;
        },[](const void* opaque,double sourceTick) noexcept {
            const auto& view = *static_cast<const Projection*>(opaque);
            const auto tick = sourceTick+view.origin;
            return view.performed ? rampPerformedFrameAt(view.clock,tick) : rampOldFrameAt(view.clock,tick);
        }};
    };
    const Projection oldClock{clock,static_cast<double>(actual.oldNativeLaunchTick),false};
    const Projection newClock{clock,newOrigin,true};
    audio::WarpRenderPlan plan;
    plan.mode = audio::WarpMode::RePitch;
    plan.sourceFrames = mediaFrames;
    constexpr std::array markers{WarpMarker{0,0},WarpMarker{mediaFrames,10*textproj::kPPQ}};
    const audio::StreamingWarp kernel(plan,markers,rate,2);
    std::size_t nativeClip = 0;
    const audio::WarpStreamInput input{&nativeClip,[](void* opaque,std::int64_t frame,std::uint16_t channel) noexcept {
        const auto clip = *static_cast<const std::size_t*>(opaque);
        return channel == 0 ? signal(clip,frame) : rightSignal(clip,frame);
    }};
    const auto verify = [&](const NativeCutPcm& rendered, std::int64_t first, std::int64_t end) {
        for (auto frame = first; frame < end; ++frame) {
            const auto before = frame < clock.cut;
            nativeClip = before ? 0u : 2u;
            const auto rawClip = before ? 1u : 3u;
            std::array<float,2> expected{};
            if (frame >= rendered.oldNativeStart && frame < rendered.nativeStop)
                require(kernel.renderFrame(frame,input,warpClock(before ? oldClock : newClock),expected),
                        "the independent analytic Re-Pitch stride is in range");
            const auto rawFrame = starts[rawClip]+frame-(clock.cut-8000);
            expected[0] += signal(rawClip,rawFrame);
            expected[1] += rightSignal(rawClip,rawFrame);
            const auto index = static_cast<std::size_t>(frame);
            if (rendered.left[index] != expected[0] || rendered.right[index] != expected[1]) {
                std::printf("Ramp oracle mismatch at %lld: real %.12g/%.12g, expected %.12g/%.12g\n",
                    static_cast<long long>(frame),static_cast<double>(rendered.left[index]),
                    static_cast<double>(rendered.right[index]),static_cast<double>(expected[0]),static_cast<double>(expected[1]));
                require(false,"the ramp prefix, phase-rebased native suffix and inherited raw stereo must match");
            }
        }
    };
    verify(actual,clock.cut-8000,clock.cut+4*blockFrames);
    verify(actual,clock.cut+47500,clock.cut+47512);
    verify(actual,expectedEnd-2,expectedEnd+2);
    std::printf("Rounded-up native after %s ramp: sample %lld, phase %.12f, exact stereo through End %lld\n",
        completedRamp ? "completed" : "active",static_cast<long long>(clock.cut),phase,
        static_cast<long long>(expectedEnd));

    if (completedRamp) {
        const auto mode = NativeCut::FullWindowGuard;
        for (const auto savedRawStop : {false,true}) {
            const auto reference = renderNativeCut(mode,true,savedRawStop,clock);
            const auto held = renderNativeCut(mode,false,savedRawStop,clock);
            require(held.left == reference.left && held.right == reference.right,
                    "other source shapes still refuse the authored tempo history and retain old stereo");
        }
#if defined(__linux__)
        const auto replaced = renderNativeCut(NativeCut::Warm,false,false,clock,{},false,FractionalProbe::ReplaceAndStop);
        require(replaced.oldNativeStart == actual.oldNativeStart && replaced.oldNativeLaunchTick == actual.oldNativeLaunchTick,
                "the same-path refresh uses the same old native phase");
        verify(replaced,clock.cut-2,clock.cut+2);
        verify(replaced,clock.cut+47500,clock.cut+47512);
        verify(replaced,replaced.nativeStop-2,replaced.nativeStop+2);
#endif
    }

    for (const auto mode : {NativeCut::ColdNative,NativeCut::TiedStop,NativeCut::TiedBack}) {
        const auto reference = renderNativeCut(mode,true,false,clock,{},false,FractionalProbe::NaturalEnd);
        const auto held = renderNativeCut(mode,false,false,clock,{},false,FractionalProbe::NaturalEnd);
        require(held.left == reference.left && held.right == reference.right,
                "a cold ramp target or tied command renders exactly on the old ramp clock");
    }
}

void exerciseIdleNativeTimedCut() {
    constexpr std::array cases{NativeCut::Warm,NativeCut::ColdNative,NativeCut::TiedStop,NativeCut::TiedBack};
    constexpr std::array names{"warm","cold saved Start","tied Stop","tied Back"};
    for (std::size_t i = 0; i < cases.size(); ++i) {
        // With 257 output frames, the faster performed aperture reaches
        // across a raw page boundary from 7750, while the owner prime stays
        // below it. The native target is second in the plan after raw.
        const auto startFrame = cases[i] == NativeCut::ColdNative ? 7750 : 4000;
        const auto reference = renderNativeCut(cases[i],true,false,{},startFrame);
        const auto actual = renderNativeCut(cases[i],false,false,{},startFrame);
        require(reference.left == actual.left && reference.right == actual.right,
                "the idle native saved Start preserves exact resident or old-clock stereo PCM");
        std::printf("Idle native timed Scene %s: exact stereo PCM\n",names[i]);
    }
}

std::int64_t compensatedTrack(const RealizedGraph& realized) {
    auto track = std::int64_t{0};
    require(realized.planEdges().size()==2,"the persisted graph has two ordinary routes to Main");
    for (const auto& edge : realized.planEdges()) {
        const auto* line = realized.graph().edgeLine(edge.from,edge.to,edge.bus);
        require(line && edge.bus==Bus::Main && edge.key.toTrack==9,"each planned route has its Main edge");
        if (line->delay()==0) continue;
        require(track==0 && line->delay()==savedDelay,"only one ordinary edge has positive compensation");
        track=edge.key.fromTrack;
    }
    return track;
}

void exerciseMixerPdc(std::string_view mode) {
    constexpr Clock clock{};
    constexpr auto cut = clock.cut;
    constexpr auto startA = cut - 8000;
    const bool warm = mode == "warm";
    const bool cold = mode == "cold";
    const bool cancel = mode == "cancel";
    const bool disableHistory = mode == "disable-history";
    const bool otherTap = mode == "other-tap";
    const auto startB = cold ? blockFrames : cut - 6000;
    constexpr auto impulseAt = cut - 39;
    constexpr auto heardAt = impulseAt + savedDelay;
    constexpr auto renderEnd = cut + savedDelay + 3 * blockFrames;
    const auto pulseFrame = impulseAt - startB + starts[1];
    test::TempDirectory folder{"persisted_track_delay_scene",mode.data()};
    auto store = persistedProject(folder,clock,true,savedDelay,pulseFrame);
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(),"load a persisted two-track raw Scene with only saved track delay");
    session.transport().play();
    std::vector<float> left(static_cast<std::size_t>(renderEnd)), right(left.size());
    Playback playback{session,left,clock,right};
    const auto allocations = test::sceneClockCallbackAllocations();
    const auto fileIo = audio::callbackFileIo.load();
    if (cold) {
        playback.through(startB);
        startSource(*store,session,1);
    }
    playback.through(startA);
    startSource(*store,session,0);
    if (!cold) {
        playback.through(startB);
        startSource(*store,session,1);
    }
    playback.through(clock.prepareAt());
    const auto before = trackStates(session);
    require(playback.transitionCount==2 && before[0].run && before[1].run &&
            session.graph().renderedLatency()==savedDelay,"both raw voices run with exactly the saved graph PDC");
    const auto* adopted = session.graph().adoptedTransportState();
    require(compensatedTrack(*session.graph().current())==2,"the old adopted mixer delays raw B");
    const auto history = session.graph().stats().historyCarried;
    if (otherTap) store->db().exec("UPDATE mixer_strip SET track_id=2 WHERE track_id=1");
    const auto staged = session.prepareSceneLaunch(*store,20,bar);
    std::printf("Persisted mixer PDC %.*s: old latency %d, staged %d%s%s\n",
        static_cast<int>(mode.size()), mode.data(), session.graph().renderedLatency(), staged,
        staged ? "" : ", ", staged ? "" : session.error().c_str());
    const auto commits = warm && staged;
    require(compensatedTrack(*session.graph().current())==(staged && otherTap ? 1 : 2),
            "the candidate's delayed edge is identified separately from scalar graph latency");
    require(session.graph().currentGraph()->latencySamples()==savedDelay &&
            session.graph().adoptedTransportState()==adopted,"candidate and actually adopted graph report equal PDC");
    if (cancel && staged) {
        playback.through(cut-10);
        LaunchRequest request;
        request.kind=LaunchRequestKind::CancelScene;
        request.incarnation=session.launchIncarnation();
        request.scene=20;
        require(session.submitLaunchGesture({&request,1}),"owner cancels the Scene after the impulse is in the old ring");
    }
    if (disableHistory) session.graph().setKeepHistory(false);
    playback.through(renderEnd);
    const auto after = trackStates(session);
    const auto latency = session.graph().renderedLatency();
    const auto carried = session.graph().stats().historyCarried - history;
    const auto selectedClock = session.beginRender().bpmAtTick(bar);
    require(latency==savedDelay,"the selected graph keeps exactly the original compensation delay");
    if (commits) {
        require(playback.crossed && playback.openCrossingBpm==120 && playback.transitionCount==4 &&
                playback.transitions[2].sample==cut && playback.transitions[3].sample==cut &&
                playback.sceneCount==1 && playback.scenes[0].sample==cut &&
                selectedClock==140 && after[0].clip==clips[2] && after[1].clip==clips[3] &&
                after[0].run!=before[0].run && after[1].run!=before[1].run,
                "both raw starts, Scene receipt and tempo share one interior performed cut");
    } else {
        require(playback.transitionCount==2 && playback.sceneCount==0 && selectedClock==120 &&
                after[0].clip==before[0].clip && after[1].clip==before[1].clip &&
                after[0].run==before[0].run && after[1].run==before[1].run,
                "a canceled or rejected cut keeps both old runs and the clock");
    }
    auto mismatches = std::int64_t{0};
    auto firstMismatch = std::int64_t{-1};
    std::array<float,2> heard{};
    for (auto frame=std::int64_t{0};frame<renderEnd;++frame) {
        const auto delayed = frame-savedDelay;
        const auto aClip = commits && frame>=cut ? 2u : 0u;
        const auto bClip = commits && delayed>=cut ? 3u : 1u;
        const auto channel = [&](std::size_t c, std::size_t clip, std::int64_t source) {
            return c==0 ? signal(clip,source) : rightSignal(clip,source);
        };
        for (auto c=std::size_t{0};c<2;++c) {
            auto want = frame>=startA ? channel(c,aClip,frame-startA+starts[aClip]) : 0.0f;
            if (delayed>=startB) {
                auto dry = channel(c,bClip,delayed-startB+starts[bClip]);
                if (delayed==impulseAt) {
                    heard[c]=(c==0 ? left : right)[static_cast<std::size_t>(frame)]-(want+dry);
                    dry+=dryImpulse[c];
                }
                want+=dry;
            }
            if ((c==0 ? left : right)[static_cast<std::size_t>(frame)]!=want) {
                if (firstMismatch<0) firstMismatch=frame;
                ++mismatches;
            }
        }
    }
    std::printf("Mixer PDC stereo %.*s: cut %lld, L %d, carried %lld, dry impulse %lld %.6f/%.6f, mismatches %lld first %lld; alloc %u I/O %u\n",
        static_cast<int>(mode.size()),mode.data(),static_cast<long long>(cut),latency,static_cast<long long>(carried),
        static_cast<long long>(heardAt),heard[0],heard[1],static_cast<long long>(mismatches),
        static_cast<long long>(firstMismatch),test::sceneClockCallbackAllocations()-allocations,
        audio::callbackFileIo.load()-fileIo);
    require(mismatches==0 && heard==dryImpulse,"sample-exact stereo includes the complete old dry ring and impulse");
    require(carried == (commits || (cancel && staged) ? 2 : 0),
            "only the dry and silent MIDI compensation histories can be carried");
    require(test::sceneClockCallbackAllocations()==allocations && audio::callbackFileIo.load()==fileIo,
            "timed PDC callbacks allocate nothing and do no file I/O");
    require(staged,"persisted mixer-delay Scene was not staged");
}

void exerciseMixerPdcNativeCut() {
    for (const auto mode : {NativeCut::Warm, NativeCut::ColdNative}) {
        const auto savedFrame = mode == NativeCut::Warm ? 4000 : 7750;
        const auto reference = renderNativeCut(mode,true,false,{},savedFrame,true);
        const auto paged = renderNativeCut(mode,false,false,{},savedFrame,true);
        require(paged.left == reference.left && paged.right == reference.right,
                "the compensated native saved Start and dry impulse match exact stereo");
        std::printf("Mixer-compensated idle native Scene %s: exact stereo, delay %d\n",
                    mode == NativeCut::Warm ? "warm" : "cold",savedDelay);
    }
    const auto reference = renderNativeCut(NativeCut::Warm,true,false,{},{},true);
    const auto active = renderNativeCut(NativeCut::Warm,false,false,{},{},true);
    require(active.left == reference.left && active.right == reference.right,
            "an active native track preserves both adopted runs and compensated output");
    std::printf("Mixer-compensated active native Scene: both ready targets refused, exact old stereo\n");
}

constexpr auto dormantClip = std::int64_t{301};

void saveDormantComplex(Store& store, bool quantized) {
    auto& db = store.db();
    db.exec("INSERT INTO scenes(id,ord,tempo_bpm,tempo_enabled) VALUES(30,2,120,0);"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id,has_stop) VALUES(2,30,NULL,1);");
    constexpr auto sourceFrames = 48000u;
    constexpr auto ticks = 2 * textproj::kPPQ;
    SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,loop_enabled) "
                              "VALUES(301,1,'audio',0,?,0)");
    clip.bind(1,ticks); clip.exec();
    const auto warp = audio::writeWarpMap(std::array<WarpMarker,2>{{{0,0},{sourceFrames,ticks}}},sourceFrames);
    require(static_cast<bool>(warp),"encode the dormant Complex source window");
    SQLite::Statement sound(db,"INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                              "VALUES(301,101,48000,1,'complex',?)");
    sound.bind(1,warp.bytes.data(),static_cast<int>(warp.bytes.size())); sound.exec();
    db.exec("INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,30,301)");
    SQLite::Statement launch(db,"INSERT INTO clip_launch(clip_id,legato,ram_mode,clip_fade,launch_quant) "
                               "VALUES(301,0,0,0,?)");
    launch.bind(1,quantized ? 8 : 1); launch.exec();
}

void postDormantComplex(Session& session) {
    LaunchRequest request;
    request.kind = LaunchRequestKind::SlotPress;
    request.incarnation = session.launchIncarnation();
    request.track = 1;
    request.scene = 30;
    request.clip = dormantClip;
    require(session.postLaunchGesture({&request,1}),"queue the saved Complex slot through the driver");
}

void verifyDormantCompensation(const RealizedGraph& graph) {
    require(graph.graph().latencySamples() == savedDelay && compensatedTrack(graph) == 2,
            "the raw B route keeps the exact same dry tap with the Complex delay");
    auto silentTaps = 0;
    for (const auto& edge : graph.chainEdges()) {
        const auto* line = graph.graph().edgeLine(edge.from,edge.to,edge.bus);
        require(line != nullptr,"have every chain edge");
        if (line->delay() == 0) continue;
        require(line->delay() == savedDelay && edge.key.leg == RealizedGraph::ChainKey::Leg::Into &&
                edge.key.name == 2 && (edge.key.track == 1 || edge.key.track == 9),
                "the only additional compensated edges are silent MIDI sources");
        ++silentTaps;
    }
    require(silentTaps == 2,"the Complex bank delay compensates its track's MIDI source and Main");
}

void substitutePendingOverlay(Session& session, const Store& store) {
    const auto model = rows::readModel(store);
    const auto project = readClipProject(store,model,true);
    const auto tempo = TempoMap::fromRows(model.tempo);
    std::vector<std::string> problems;
    const auto bank = prepareStoredLaunchProject(*project,tempo,rate,2,blockFrames,session.launchIncarnation(),problems);
    require(bank && bank->clip(dormantClip) && bank->clip(dormantClip)->latencySamples() == savedDelay && problems.empty(),
            "independently prepare a compatible, equally latent Complex launch bank");
    const auto runtime = std::make_shared<LaunchAudioRuntime>(bank,std::vector<std::int64_t>{1,2},blockFrames);
    ClipPlayback donor(project,session.transport(),rate,2,blockFrames);
    donor.attachLaunchAudio(1,runtime,true);
    const auto sources = donor.sourcesFor(1);
    require(sources.size() == 1 && TimedSceneOverlayTestAccess::reuse(*session.clips(),*sources.front()),
            "substitute the pending graph's overlay handle without changing any route or latency");
}

void exerciseDormantComplexCut(std::string_view mode) {
    constexpr Clock clock{};
    constexpr auto cut = clock.cut;
    constexpr auto startA = cut - 8000;
    const bool warm = mode == "warm";
    const bool cold = mode == "cold";
    const bool restored = mode == "restore";
    const bool wrongOwner = restored || mode == "different-owner";
    const bool active = mode == "active";
    const bool transition = mode == "transition";
    const auto startB = cold ? blockFrames : cut - 6000;
    constexpr auto aPulse = cut - 39;
    constexpr auto bPulse = cut - 17;
    constexpr auto end = cut + savedDelay + 3 * blockFrames;
    test::TempDirectory folder{"dormant_complex_scene",mode.data()};
    auto store = persistedProject(folder,clock,true,0,bPulse-startB+starts[1],false,aPulse-startA+starts[0]);
    saveDormantComplex(*store,transition);
    store.reset();
    StoreError error{};
    store = Store::open(folder.path() / "song.adi",error);
    require(static_cast<bool>(store),"reopen saved raw and dormant Complex slots");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(),"load the stored dormant Complex worker");
    session.transport().play();
    std::vector<float> left(static_cast<std::size_t>(end)), right(left.size());
    Playback playback{session,left,clock,right};
    const auto allocations = test::sceneClockCallbackAllocations();
    const auto fileIo = audio::callbackFileIo.load();
    if (cold) {
        playback.through(startB);
        startSource(*store,session,1);
    }
    playback.through(startA);
    startSource(*store,session,0);
    if (!cold) {
        playback.through(startB);
        startSource(*store,session,1);
    }
    if (active) {
        playback.through(cut-5000);
        postDormantComplex(session);
    }
    playback.through(clock.prepareAt());
    const auto old = trackStates(session);
    require(old[0].clip == (active ? dormantClip : clips[0]) && old[1].clip == clips[1] &&
            old[0].run && old[1].run,"have the exact outgoing runs");
    const auto* oldClips = session.clips();
    const auto* adopted = session.graph().adoptedTransportState();
    const auto carried = session.graph().stats().historyCarried;
    verifyDormantCompensation(*session.graph().current());
    if (!session.prepareSceneLaunch(*store,20,bar)) throw std::runtime_error(session.error());
    require(session.graph().adoptedTransportState() == adopted && session.clips() != oldClips,
            "a separate prepared graph is pending while the prior graph is adopted");
    verifyDormantCompensation(*session.graph().current());
    if (wrongOwner) substitutePendingOverlay(session,*store);
    if (transition) postDormantComplex(session);

    playback.through(clock.crossingStart()+blockFrames);
    if (restored) {
        require(session.graph().adoptedTransportState() == adopted && playback.sceneCount == 0,
                "the driver vetoes the wrong overlay before the owner restores the graph");
        require(session.refresh(*store),"restore the old clock through real owner reconciliation");
        verifyDormantCompensation(*session.graph().current());
    }
    playback.through(end);
    const auto after = trackStates(session);
    const auto bpm = session.beginRender().bpmAtTick(bar);
    require(session.graph().renderedLatency() == savedDelay && playback.crossed && playback.openCrossingBpm == 120,
            "the old callback opens at 120 with 2048 samples of latency");
    require(playback.sceneCount == (warm ? 1u : 0u) && bpm == (warm ? 140 : 120),
            "the clock changes only with the complete raw Scene");
    if (warm) {
        require(after[0].clip == clips[2] && after[1].clip == clips[3] && playback.transitionCount == 4 &&
                playback.scenes[0].sample == cut && playback.transitions[2].sample == cut &&
                playback.transitions[3].sample == cut,"both inherited starts happen at the same exact cut");
    } else {
        require(after[1].clip == old[1].clip && after[1].run == old[1].run,"the original dry run stays adopted");
        if (transition) {
            require(after[0].clip == dormantClip && playback.transitionCount == 3 &&
                    playback.transitions[2].sample == cut && playback.transitions[2].newClip == dormantClip,
                    "the competing Complex Start occurs once under the old clock");
        } else {
            require(after[0].clip == old[0].clip && after[0].run == old[0].run &&
                    playback.transitionCount == (active ? 3u : 2u),"a refused cut preserves the original overlay run");
        }
    }
    require(session.graph().stats().historyCarried-carried == (warm || restored ? 3 : 0),
            "only a selected graph carries the three graph-owned histories");
    require(test::sceneClockCallbackAllocations() == allocations && audio::callbackFileIo.load() == fileIo,
            "Scene and restoration callbacks allocate nothing and perform no file I/O");

    if (!active && !transition) {
        for (auto frame = std::int64_t{0}; frame < end; ++frame) {
            const auto logical = frame - savedDelay;
            const auto a = warm && logical >= cut ? 2u : 0u;
            const auto b = warm && logical >= cut ? 3u : 1u;
            const auto wave = [&](std::size_t clip, std::int64_t start, std::size_t channel) {
                const auto source = logical - start + starts[clip];
                return logical < start ? 0.0f : (channel == 0 ? signal(clip,source) : rightSignal(clip,source));
            };
            for (auto channel = std::size_t{0}; channel < 2; ++channel) {
                auto expected = wave(a,startA,channel) + wave(b,startB,channel);
                if (logical == aPulse) expected += overlayImpulse[channel];
                if (logical == bPulse) expected += dryImpulse[channel];
                require((channel == 0 ? left : right)[static_cast<std::size_t>(frame)] == expected,
                        "retain the original overlay and dry impulses, with sample-exact stereo");
            }
        }
    }
    std::printf("Dormant Complex timed raw Scene %.*s: 2048 frames, %.0f BPM, %zu receipts, no callback faults\n",
                static_cast<int>(mode.size()),mode.data(),bpm,playback.sceneCount);
}

constexpr auto bufferedComplexStart = Clock{}.cut - 8000;
constexpr auto bufferedRawStart = Clock{}.cut - 512;
constexpr auto bufferedRenderEnd = Clock{}.cut + savedDelay + 3 * blockFrames;

std::array<std::vector<float>,2> renderBufferedComplexHistory(bool cold, bool scene) {
    constexpr Clock clock{};
    const auto dryStart = cold ? blockFrames : clock.cut - 6000;
    test::TempDirectory folder{"buffered_complex_scene",scene ? "offer" : "reference"};
    auto store = persistedProject(folder,clock,true);
    saveDormantComplex(*store,false);
    store.reset();
    StoreError error{};
    store = Store::open(folder.path() / "song.adi",error);
    require(static_cast<bool>(store),"reopen the saved Complex and raw slots");

    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{}, {2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(),"load the saved Complex bank");
    session.transport().play();
    std::array pcm{std::vector<float>(static_cast<std::size_t>(bufferedRenderEnd)),
                   std::vector<float>(static_cast<std::size_t>(bufferedRenderEnd))};
    Playback playback{session,pcm[0],clock,pcm[1]};
    const auto allocated = test::sceneClockCallbackAllocations();
    const auto reads = audio::callbackFileIo.load();
    if (cold) {
        playback.through(dryStart);
        startSource(*store,session,1);
    }
    playback.through(bufferedComplexStart);
    postDormantComplex(session);
    if (!cold) {
        playback.through(dryStart);
        startSource(*store,session,1);
    }
    playback.through(bufferedRawStart);
    require(trackStates(session)[0].clip == dormantClip,"the worker Complex clip plays before the raw replacement");
    startSource(*store,session,0);
    playback.through(clock.prepareAt());
    const auto old = trackStates(session);
    require(old[0].clip == clips[0] && old[1].clip == clips[1] && old[0].run && old[1].run &&
            playback.transitionCount == 3 && playback.transitions[2].sample == bufferedRawStart &&
            playback.transitions[2].oldClip == dormantClip && playback.transitions[2].newClip == clips[0],
            "raw has already replaced Complex while its rendered history still fits in the delay");
    verifyDormantCompensation(*session.graph().current());
    const auto* adopted = session.graph().adoptedTransportState();
    const auto carried = session.graph().stats().historyCarried;
    if (scene) {
        if (!session.prepareSceneLaunch(*store,20,bar)) throw std::runtime_error(session.error());
        verifyDormantCompensation(*session.graph().current());
        require(session.graph().adoptedTransportState() == adopted,"the Scene offer waits behind the actual prior ring");
    }
    playback.through(clock.crossingStart()+blockFrames);
    if (scene && cold) {
        require(session.graph().adoptedTransportState() == adopted && playback.sceneCount == 0,
                "the cold target cannot select a different overlay owner");
        require(session.refresh(*store),"reconcile the cold offer while delayed Complex is still audible");
        verifyDormantCompensation(*session.graph().current());
    }
    playback.through(bufferedRenderEnd);
    const auto after = trackStates(session);
    const bool commits = scene && !cold;
    const auto bpm = session.beginRender().bpmAtTick(bar);
    require(playback.crossed && playback.openCrossingBpm == 120 && session.graph().renderedLatency() == savedDelay &&
            playback.sceneCount == (commits ? 1u : 0u) && bpm == (commits ? 140 : 120),
            "a cold raw target keeps the clock on the same adopted delayed history");
    if (commits) {
        require(playback.transitionCount == 5 && playback.scenes[0].sample == clock.cut &&
                playback.transitions[3].sample == clock.cut && playback.transitions[4].sample == clock.cut &&
                playback.transitions[3].oldRun == old[0].run && playback.transitions[4].oldRun == old[1].run &&
                after[0].clip == clips[2] && after[1].clip == clips[3],
                "the warm Scene inherits both raw runs while the old Complex PCM is still delayed");
    } else {
        require(playback.transitionCount == 3 && after[0].clip == old[0].clip && after[0].run == old[0].run &&
                after[1].clip == old[1].clip && after[1].run == old[1].run,"retain both original raw runs");
    }
    require(session.graph().stats().historyCarried-carried == (scene ? 3 : 0) &&
            test::sceneClockCallbackAllocations() == allocated && audio::callbackFileIo.load() == reads,
            "the overlay stays owned and processing has no callback allocations or file I/O");
    return pcm;
}

void exerciseBufferedComplexHistory() {
    constexpr auto cut = Clock{}.cut;
    constexpr auto newAudioAt = cut + savedDelay;
    constexpr auto complexEnds = bufferedRawStart + savedDelay;
    for (const bool cold : {false,true}) {
        const auto reference = renderBufferedComplexHistory(cold,false);
        const auto actual = renderBufferedComplexHistory(cold,true);
        const auto dryStart = cold ? blockFrames : cut - 6000;
        std::array<double,2> energy{};
        for (std::size_t c = 0; c < energy.size(); ++c) {
            const auto wave = [c](std::size_t clip, std::int64_t frame) {
                return c == 0 ? signal(clip,frame) : rightSignal(clip,frame);
            };
            for (auto frame = std::int64_t{0}; frame < bufferedRenderEnd; ++frame) {
                const auto logical = frame - savedDelay;
                const auto index = static_cast<std::size_t>(frame);
                const auto expected = cold || frame < newAudioAt ? reference[c][index]
                    : wave(2,starts[2]+logical-bufferedRawStart)+wave(3,starts[3]+logical-dryStart);
                require(actual[c][index] == expected,"retain exact old Complex and raw PCM through the delayed handover");
                if (frame >= cut && frame < complexEnds) {
                    // A has no Arrangement source and its raw start has
                    // not reached this physical output. After subtracting B,
                    // these samples can only be the old worker's PCM.
                    const auto complex = static_cast<double>(actual[c][index]) -
                        wave(1,starts[1]+logical-dryStart);
                    energy[c] += complex * complex;
                }
            }
            energy[c] = std::sqrt(energy[c] / static_cast<double>(complexEnds-cut));
            require(energy[c] > 0.01,"the suffix audibly contains genuine prior Complex PCM in both channels");
        }
        std::printf("Buffered Complex timed raw Scene %s: %lld old R3 frames still audible, RMS %.6f/%.6f, exact stereo\n",
                    cold ? "cold" : "warm",static_cast<long long>(complexEnds-cut),energy[0],energy[1]);
    }
}

constexpr auto complexTarget = std::int64_t{102};
constexpr auto savedComplexStart = std::int64_t{280280};
constexpr auto complexMapEnd = 10 * textproj::kPPQ;
constexpr auto roundedComplexStart = std::int64_t{286286};
constexpr auto roundedComplexEnd = std::int64_t{7157150};
// At the selected 143 BPM, 70,000 output frames extend past the eight
// 8,192-frame pages the short Legato path can retain. The cue itself stays
// on the last frame of the ordinary third prefilled page.
constexpr auto roundedColdComplexEnd = 70 * roundedComplexStart;

struct RoundedComplexCut {
    Clock clock;
    std::int64_t elapsed, frame, tick, logicalEnd, pcmEnd, oldInverse, newInverse;
};

void persistComplexTarget(Store& store,std::int64_t start,std::int64_t end) {
    auto& db = store.db();
    SQLite::Statement exact(db,"UPDATE clips SET time_base=0,pos_ticks=0,pos_ns=NULL,length_ns=NULL,"
                              "content_offset_ticks=?,length_ticks=? WHERE id=102");
    exact.bind(1,start);
    exact.bind(2,end-start);
    exact.exec();
    db.exec("DELETE FROM clip_playback_details WHERE clip_id=102");
    const auto warp = audio::writeWarpMap(std::array<WarpMarker,2>{{{0,0},{mediaFrames,complexMapEnd}}},mediaFrames);
    require(static_cast<bool>(warp),"encode the long two-point Complex target");
    SQLite::Statement sound(db,"UPDATE audio_clips SET warp_enabled=1,warp_mode='complex',warp_markers=? WHERE clip_id=102");
    sound.bind(1,warp.bytes.data(),static_cast<int>(warp.bytes.size()));
    sound.exec();
}

bool readyComplex(LaunchPagedAudio& reader,std::int64_t frame,std::int32_t frames) {
    const audio::CallbackScope callback;
    if (!reader.reserveWorkerCue(complexTarget,frame,frames,false)) return false;
    reader.releaseCue(complexTarget);
    return true;
}

void primeComplex(LaunchPagedAudio& reader,std::int64_t frame,std::int32_t frames) {
    {
        const audio::CallbackScope callback;
        reader.prefetch(complexTarget,frame);
    }
    const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while (!readyComplex(reader,frame,frames)) {
        require(std::chrono::steady_clock::now()<deadline,"wait for the independently requested worker page");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

std::array<std::vector<float>,2> complexReference(const Store& store,Clock tempo,std::int64_t frame,std::int32_t count) {
    TempoMap clock;
    clock.events.push_back({0,static_cast<double>(tempo.before),0});
    const auto project = readClipProject(store,rows::readModel(store),true);
    std::vector<std::string> diagnostics;
    const auto bank = prepareStoredLaunchProject(*project,clock,rate,2,blockFrames,123,diagnostics,
                                                  kSessionResidentPcmBudget,tempo.after);
    const auto* clip = bank ? bank->clip(complexTarget) : nullptr;
    require(clip && clip->pageReader() && clip->latencySamples() == savedDelay && diagnostics.empty(),
            "make a separate retimed Complex PCM control");
    auto& reader = *clip->pageReader();
    if (!readyComplex(reader,frame+count-1,1)) primeComplex(reader,frame+count-1,1);
    std::array<std::vector<float>,2> result;
    for (auto& channel : result) channel.resize(static_cast<std::size_t>(count));
    for (std::int32_t offset=0;offset<count;) {
        const auto frames = std::min(blockFrames,count-offset);
        const audio::CallbackScope callback;
        require(reader.read(complexTarget,frame+offset,frames,false),"copy the independent retimed worker PCM");
        for (std::size_t channel=0;channel<result.size();++channel)
            std::ranges::copy(reader.channel(static_cast<std::int32_t>(channel)),result[channel].begin()+offset);
        offset+=frames;
    }
    require(reader.underrunSamples()==0 && std::ranges::any_of(result[0],[](float sample) {return std::abs(sample)>.05f;}),
            "the independent control contains audible continuous PCM without misses");
    return result;
}

void exerciseComplexTarget(std::string_view mode,std::optional<RoundedComplexCut> rounded = {},bool savedStop = false) {
    const bool cold = mode == "cold";
    const bool stop = mode == "stop";
    const bool back = mode == "back";
    const bool wrongEnd = mode == "wrong-end";
    const bool commits = !cold && !stop && !back && !wrongEnd;
    auto clock = rounded ? rounded->clock : Clock{};
    clock.opensAtCut = back;
    const auto startA = clock.cut - (rounded ? rounded->elapsed : cold ? 27504 : 17947);
    const auto startB = clock.cut - 6000;
    const auto savedStart = rounded ? roundedComplexStart : savedComplexStart;
    const auto savedEnd = !rounded ? complexMapEnd : cold ? roundedColdComplexEnd : roundedComplexEnd;
    const auto cue = rounded ? rounded->frame : std::int64_t{cold ? 24575 : 16383};
    const auto cueTick = rounded ? rounded->tick : savedComplexStart + (clock.cut-startA)*textproj::kPPQ/(rate/2);
    const auto aImpulse = clock.cut - 39, bImpulse = clock.cut - 17;
    const auto checkEnd = rounded && commits;
    const auto finish = checkEnd ? rounded->logicalEnd + savedDelay + blockFrames
                                 : (cold ? 2*clock.cut : clock.cut) + savedDelay + 3*blockFrames;
    test::TempDirectory folder{savedStop ? "timed_new_complex_saved_stop" : "timed_new_complex",mode.data()};
    auto store = persistedProject(folder,clock,true,0,bImpulse-startB+starts[1],false,aImpulse-startA+starts[0],
                                  savedStop ? RawScenePeer::Stop : RawScenePeer::Start);
    persistComplexTarget(*store,savedStart,savedEnd);
    store.reset();
    StoreError error{};
    store = Store::open(folder.path()/"song.adi",error);
    require(static_cast<bool>(store),"reopen the new Complex destination and both real raw sources");
    const auto controlFrames = checkEnd ? static_cast<std::int32_t>(rounded->pcmEnd - clock.cut) : 3*blockFrames;
    const auto control = commits ? complexReference(*store,clock,cue,controlFrames) : std::array<std::vector<float>,2>{};
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{},SessionSpec{2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(),"the stored Complex overlay selects a worker before the cut");
    verifyDormantCompensation(*session.graph().current());
    session.transport().play();
    std::vector<float> left(static_cast<std::size_t>(finish)),right(left.size());
    Playback playback{session,left,clock,right};
    const auto allocations = test::sceneClockCallbackAllocations();
    const auto reads = audio::callbackFileIo.load();
    playback.through(startA);
    startSource(*store,session,0);
    playback.through(startB);
    startSource(*store,session,1);
    playback.through(clock.prepareAt());
    const auto old = trackStates(session);
    require(old[0].clip==clips[0] && old[1].clip==clips[1] && old[0].run && old[1].run,
            "both outgoing raw runs are actually adopted before preparing the scene");
    const auto* adopted = session.graph().adoptedTransportState();
    const auto history = session.graph().stats().historyCarried;
    if (rounded) {
        const auto before = session.beginRender();
        require(before.sampleAtTick(bar)==clock.cut && before.tickAtSample(clock.cut)==rounded->oldInverse,
                "the outgoing clock projects the authored tick onto the measured rounded sample");
    }
    if (!session.prepareSceneLaunch(*store,20,bar)) throw std::runtime_error("owner admission: "+session.error());
    const auto pending = TimedSceneOverlayTestAccess::pending(session,clock.cut,bar+savedEnd-cueTick);
    const auto& candidate = pending.bank;
    require(candidate && candidate->bpm()==clock.after && pending.sceneSample==clock.cut &&
            session.graph().adoptedTransportState()==adopted,
            "the new bank is published at the authored cut pending a driver transaction");
    const auto* target = candidate->clip(complexTarget);
    require(target && target->pageReader() && !target->allWorkerPhasesPrimed() && target->latencySamples()==savedDelay &&
            target->frameForTick(savedStart,clock.after)==1000 && target->frameForTick(cueTick,clock.after)==cue,
            "the actual published long worker has only a bounded aperture and the independently computed cue");
    if (rounded) {
        const auto pcmEnd = clock.cut + static_cast<std::int64_t>(target->frames()) - cue;
        require(pending.cutTick==rounded->newInverse && pending.endSample==rounded->logicalEnd &&
                pcmEnd==rounded->pcmEnd && (pending.endSample!=pcmEnd)==wrongEnd,
                "both the actual candidate clock End and independent PCM End match the rounded case");
    }
    auto& targetPages = *target->pageReader();
    const auto suffix = blockFrames-static_cast<std::int32_t>(clock.cut-clock.crossingStart());
    const auto firstReady = readyComplex(targetPages,cue,1);
    const auto completeReady = readyComplex(targetPages,cue,suffix);
    require(!cold || !targetPages.retainsRange(complexTarget,cue+1,cue+suffix),
            "the cold Complex suffix is outside the permanently retained window");
    require(firstReady && completeReady==!cold,
            "the actual candidate first page is ready, with precisely the mandatory next page cold when requested");
    if (cold) require(!readyComplex(targetPages,cue+1,1),
                      "the first sample of the mandatory next page has no lease");
    verifyDormantCompensation(*session.graph().current());
    if (stop || back) {
        playback.through(clock.crossingStart());
        if (back) {
            LaunchRequest request;
            request.kind=LaunchRequestKind::BackToArrangement;
            request.incarnation=session.launchIncarnation();
            request.track=2;
            require(session.postLaunchGesture({&request,1}),"post an exact-cut Back before the driver claims the scene");
        } else {
            OpRequest request;
            request.opType="session.stopTrack";
            request.payload={{"track",2},{"incarnation",session.launchIncarnation()}};
            require(OpJournal(*store).commit(request).ok,"post Stop on the old clock's exact Bar");
        }
    } else playback.through(clock.crossingStart());
    playback.through(clock.crossingStart()+blockFrames);
    require(playback.crossed && playback.openCrossingBpm==clock.before && playback.sceneCount==(commits ? 1u : 0u) &&
            session.beginRender().bpmAtTick(bar)==(commits ? clock.after : clock.before),
            "the complete old-clock callback opens before the atomic driver decision");
    if (commits) {
        const auto& scene = playback.scenes[0];
        const auto& worker = playback.transitions[2];
        const auto& raw = playback.transitions[3];
        require(scene.sample==clock.cut && scene.tick==bar && scene.tempoBpm==clock.after &&
                playback.transitionCount==4 && worker.oldRun==old[0].run && worker.newClip==complexTarget &&
                worker.sample==clock.cut && worker.sourceTick==cueTick && raw.track==2 && raw.oldRun==old[1].run &&
                raw.oldClip==clips[1] && raw.newClip==(savedStop ? 0 : clips[3]) && raw.sample==clock.cut &&
                !raw.arrangement && (!savedStop || raw.newRun==0),
                "one receipt settles the worker Start and the second track's saved action at the cut");
    } else if (stop || back) {
        const auto& edge = playback.transitions[2];
        require(playback.transitionCount==3 && edge.track==2 && edge.oldRun==old[1].run && edge.newClip==0 &&
                edge.sample==clock.cut && edge.arrangement==back,
                "the independently posted command settles once under the original clock");
    } else {
        const auto now = trackStates(session);
        require(playback.transitionCount==2 && now[0].run==old[0].run && now[1].run==old[1].run &&
                session.graph().adoptedTransportState()==adopted,"the refused cue leaves both raw runs owned and adopted");
    }
    require(session.graph().renderedLatency()==savedDelay &&
            session.graph().stats().historyCarried-history==(commits ? 3u : 0u),
            "the old shared ring and the three checked graph paths carry delay only with the commit");
    if (cold) {
        require(!readyComplex(targetPages,cue,suffix),"the required page is still cold after the denied transaction");
        primeComplex(targetPages,cue,suffix);
    }
    if (checkEnd) primeComplex(targetPages,cue+controlFrames-1,1);
    if (!commits) require(session.refresh(*store),"reconcile the rejected offer against its actual old adopted graph");
    playback.through(finish);
    if (savedStop && !checkEnd) {
        const auto expectedTransitions = commits ? 4u : 2u + (stop || back);
        require(playback.transitionCount==expectedTransitions,
                "only the committing Scene or the independently posted command stops the old raw track once");
    }
    if (checkEnd) {
        const auto& end = playback.transitions[4];
        require(playback.transitionCount==5 && end.track==1 && end.oldClip==complexTarget && end.newClip==0 &&
                end.sample==rounded->logicalEnd && end.oldRun==playback.transitions[2].newRun,
                "the selected worker stops at its measured exclusive End before compensation");
    }
    require(playback.sceneCount==(commits ? 1u : 0u) && targetPages.underrunSamples()==0 &&
            test::sceneClockCallbackAllocations()==allocations && audio::callbackFileIo.load()==reads,
            "no late Scene, worker miss, callback allocation or file read");
    for (std::int64_t frame=0;frame<finish;++frame) {
        const auto logical=frame-savedDelay;
        for (std::size_t channel=0;channel<2;++channel) {
            const auto raw = [&](std::size_t source,std::int64_t start) {
                const auto position=logical-start+starts[source];
                return logical<start ? 0.0f : channel==0 ? signal(source,position) : rightSignal(source,position);
            };
            auto a = raw(0,startA);
            if (commits && logical>=clock.cut) {
                const auto sourceOffset = static_cast<std::size_t>(logical-clock.cut);
                a = sourceOffset < control[channel].size() ? control[channel][sourceOffset] : 0.0f;
            }
            auto b = raw(1,startB);
            if (logical>=clock.cut) {
                if (stop || back || (commits && savedStop)) b=0.0f;
                else if (commits) b=raw(3,startB);
            }
            if (logical==aImpulse) a+=overlayImpulse[channel];
            if (logical==bImpulse) b+=dryImpulse[channel];
            const auto got=(channel==0 ? left : right)[static_cast<std::size_t>(frame)];
            if (got!=a+b) {
                std::fprintf(stderr,"PCM %.*s differs at physical %lld ch %zu: %.9g vs %.9g\n",
                    static_cast<int>(mode.size()),mode.data(),static_cast<long long>(frame),channel,
                    static_cast<double>(got),static_cast<double>(a+b));
                throw std::runtime_error("same-copy exact compensated stereo oracle");
            }
        }
    }
    std::printf("Timed new Complex%s %.*s: logical cut %lld, cue %lld / %lld, first/suffix %d/%d, delay %d, receipt %zu, exact stereo\n",
        savedStop ? " with saved raw Stop" : "",static_cast<int>(mode.size()),mode.data(),static_cast<long long>(clock.cut),static_cast<long long>(cue),
        static_cast<long long>(cueTick),firstReady ? 1 : 0,completeReady ? 1 : 0,savedDelay,playback.sceneCount);
    if (rounded) std::printf("Rounded Complex %d→%d raw inverses %lld/%lld, exclusive End projected/PCM %lld/%lld\n",
        clock.before,clock.after,static_cast<long long>(rounded->oldInverse),static_cast<long long>(rounded->newInverse),
        static_cast<long long>(rounded->logicalEnd),static_cast<long long>(rounded->pcmEnd));
}

void exerciseComplexContinuation(std::string_view mode) {
    const bool warm = mode == "warm";
    const bool cold = mode == "cold";
    const bool stop = mode == "stop";
    const bool back = mode == "back";
    const bool idle = mode == "idle";
    const bool endAtCut = mode == "end-at-cut";
    const bool changedCell = mode == "changed-cell";
    const bool manual = stop || back;
    Clock clock;
    clock.opensAtCut = back;
    const auto startA = clock.cut - (cold ? 27504 : 17947);
    const auto startB = clock.cut - 6000;
    const auto gainAt = startB + 2*blockFrames;
    const auto endB = clock.cut + (endAtCut ? 0 : 2*blockFrames);
    const auto cue = cold ? 24575 : 16383;
    const auto cueTick = savedComplexStart + (clock.cut-startA)*textproj::kPPQ/(rate/2);
    const auto aImpulse = clock.cut - 39, bImpulse = clock.cut - 17;
    const auto finish = (cold ? 2*clock.cut : clock.cut) + savedDelay + 3*blockFrames;
    test::TempDirectory folder{"timed_new_complex_no_stop",mode.data()};
    auto store = persistedProject(folder,clock,true,0,bImpulse-startB+starts[1],false,aImpulse-startA+starts[0],
                                  RawScenePeer::NoStop);
    persistComplexTarget(*store,savedComplexStart,complexMapEnd);
    {
        auto& db = store->db();
        db.exec("UPDATE clip_launch SET ram_mode=0 WHERE clip_id=201");
        const auto length = (endB-startB)*1'000'000'000/rate;
        SQLite::Statement clipLength(db,"UPDATE clips SET length_ns=? WHERE id=201");
        clipLength.bind(1,length);
        clipLength.exec();
        SQLite::Statement sourceEnd(db,"UPDATE clip_playback_details SET source_end_ns=content_offset_ns+? WHERE clip_id=201");
        sourceEnd.bind(1,length);
        sourceEnd.exec();
    }
    store.reset();
    StoreError error{};
    store = Store::open(folder.path()/"song.adi",error);
    require(static_cast<bool>(store),"reopen the saved No Stop and the independent source windows");
    const auto control = warm ? complexReference(*store,clock,cue,3*blockFrames) : std::array<std::vector<float>,2>{};
    Session session;
    session.graph().setFadeFrames(0);
    if (!session.load(*store,{},SessionSpec{2,rate,blockFrames})) throw std::runtime_error(session.error());
    require(session.problems().empty(),"build the overlay and paged physical track");
    verifyDormantCompensation(*session.graph().current());
    session.transport().play();
    std::vector<float> left(static_cast<std::size_t>(finish)),right(left.size());
    Playback playback{session,left,clock,right};
    const auto allocations = test::sceneClockCallbackAllocations();
    const auto reads = audio::callbackFileIo.load();
    playback.through(startA);
    startSource(*store,session,0);
    if (!idle) {
        playback.through(startB);
        startSource(*store,session,1);
        playback.pacePaged = true;
        playback.through(gainAt);
        if (!changedCell) {
            const auto run = trackStates(session)[1].run;
            require(run && session.postLaunchClipGainEdit({2,clips[1],session.launchIncarnation(),run,0.5f,ClipUpdateRate::None}),
                    "apply half gain to the exact B run on the old clock");
        }
    }
    playback.through(clock.prepareAt());
    const auto old = trackStates(session);
    require(old[0].clip==clips[0] && old[0].run && old[1].clip==(idle ? 0 : clips[1]) && (old[1].run==0)==idle,
            "observe the actual adopted B run or idle state before the ticket");
    const auto* adopted = session.graph().adoptedTransportState();
    const auto history = session.graph().stats().historyCarried;
    if (!session.prepareSceneLaunch(*store,20,bar)) throw std::runtime_error("owner admission: "+session.error());
    const auto pending = TimedSceneOverlayTestAccess::pending(session,clock.cut,bar+complexMapEnd-cueTick);
    require(pending.bank && pending.adoptedBank && pending.sceneSample==clock.cut && pending.bank->bpm()==clock.after &&
            session.graph().adoptedTransportState()==adopted,"the Scene waits on the adopted overlay");
    const auto* beforeRaw = pending.adoptedBank->clip(clips[1]);
    const auto* afterRaw = pending.bank->clip(clips[1]);
    const auto* target = pending.bank->clip(complexTarget);
    require(beforeRaw && afterRaw && beforeRaw->pageReader() && beforeRaw->pageReader()==afterRaw->pageReader() &&
            target && target->pageReader() && target->frameForTick(cueTick,clock.after)==cue,
            "both graphs declare the same paged raw reader and the candidate has the exact new worker cue");
    auto& rawPages = *afterRaw->pageReader();
    auto& targetPages = *target->pageReader();
    const auto suffix = blockFrames-static_cast<std::int32_t>(clock.cut-clock.crossingStart());
    if (!idle && !endAtCut) {
        const audio::CallbackScope callback;
        require(rawPages.reserveCue(clips[1],starts[1]+6000,suffix,false,false),"the actual B suffix is ready");
        rawPages.releaseCue(clips[1]);
    }
    require(readyComplex(targetPages,cue,1) && readyComplex(targetPages,cue,suffix)==!cold,
            "observe the actual candidate first and required suffix worker pages");
    if (changedCell) {
        const auto savedNoStop = readClipProject(*store,rows::readModel(*store),true);
        store->db().exec("UPDATE clip_slots SET has_stop=1 WHERE track_id=2 AND scene_id=20");
        const auto savedStop = readClipProject(*store,rows::readModel(*store),true);
        require(!sameStoredLaunchSources(*savedNoStop,*savedStop),"saved Stop changes the source catalog identity");
        require(session.refresh(*store) && !TimedSceneOverlayTestAccess::pending(session,clock.cut,bar).bank,
                "changing the saved cell withdraws the old No Stop ticket before the driver claims it");
    }
    playback.through(clock.crossingStart());
    if (back) {
        LaunchRequest request;
        request.kind=LaunchRequestKind::BackToArrangement;
        request.incarnation=session.launchIncarnation();
        request.track=2;
        require(session.postLaunchGesture({&request,1}),"post Back exactly before the old grid opens");
    } else if (stop) {
        OpRequest request;
        request.opType="session.stopTrack";
        request.payload={{"track",2},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(request).ok,"post Stop for the old grid");
    }
    playback.through(clock.crossingStart()+blockFrames);
    const auto after = trackStates(session);
    const auto priorEdges = idle ? 1u : 2u;
    require(playback.crossed && playback.openCrossingBpm==clock.before && playback.sceneCount==(warm ? 1u : 0u) &&
            playback.transitionCount==priorEdges+(warm || manual || endAtCut) &&
            session.beginRender().bpmAtTick(bar)==(warm ? clock.after : clock.before) &&
            session.graph().renderedLatency()==savedDelay &&
            (changedCell || session.graph().stats().historyCarried-history==(warm ? 3u : 0u)),
            "only the complete timed transaction changes the clock and carries compensation");
    if (warm) {
        const auto& scene = playback.scenes[0];
        const auto& edge = playback.transitions[priorEdges];
        require(scene.sample==clock.cut && scene.tick==bar && scene.tempoBpm==clock.after &&
                edge.track==1 && edge.oldRun==old[0].run && edge.newClip==complexTarget &&
                edge.sourceTick==cueTick && edge.sample==clock.cut && after[1].run==old[1].run,
                "the sole inherited Start leaves B on the same run");
    } else {
        require(after[0].run==old[0].run && (changedCell || session.graph().adoptedTransportState()==adopted),
                "the rejected Scene preserves the adopted A run and overlay");
    }
    if (manual || endAtCut) {
        const auto& edge = playback.transitions[priorEdges];
        require(edge.track==2 && edge.oldRun==old[1].run && edge.newClip==0 && edge.sample==clock.cut &&
                edge.arrangement==back && after[1].run==0,
                "the independent Stop, Back or physical End settles once under the original clock");
    } else {
        require(after[1].clip==old[1].clip && after[1].run==old[1].run,"B keeps its exact run identity or stays idle");
    }
    if (cold) primeComplex(targetPages,cue,suffix);
    if (!warm && !changedCell) require(session.refresh(*store),"reconcile the unperformed Scene");
    playback.through(finish);
    if (warm || cold || changedCell) {
        const auto& edge = playback.transitions[priorEdges+warm];
        require(edge.track==2 && edge.oldRun==old[1].run && edge.newClip==0 && edge.sample==endB && !edge.arrangement,
                "the original B run stops at its own exclusive physical End");
    }
    require(playback.transitionCount==priorEdges+(!idle)+warm && playback.sceneCount==(warm ? 1u : 0u) &&
            targetPages.underrunSamples()==0 && rawPages.underrunSamples()==0 &&
            test::sceneClockCallbackAllocations()==allocations && audio::callbackFileIo.load()==reads,
            "no delayed Scene, extra edge, callback read, allocation or missed page");
    const auto bStop = manual ? clock.cut : endB;
    for (std::int64_t frame=0;frame<finish;++frame) {
        const auto logical = frame-savedDelay;
        for (std::size_t channel=0;channel<2;++channel) {
            const auto wave = [channel](std::size_t source,std::int64_t position) {
                return channel==0 ? signal(source,position) : rightSignal(source,position);
            };
            auto a = logical<startA ? 0.0f : wave(0,starts[0]+logical-startA);
            if (logical==aImpulse) a+=overlayImpulse[channel];
            if (warm && logical>=clock.cut) a=control[channel][static_cast<std::size_t>(logical-clock.cut)];
            auto b = idle || logical<startB || logical>=bStop ? 0.0f : wave(1,starts[1]+logical-startB);
            if (!idle && logical==bImpulse) b+=dryImpulse[channel];
            if (!changedCell && logical>=gainAt) b*=0.5f;
            const auto actual = (channel==0 ? left : right)[static_cast<std::size_t>(frame)];
            if (actual!=a+b) {
                std::fprintf(stderr,"No Stop %.*s differs at physical %lld ch %zu: %.9g vs %.9g\n",
                    static_cast<int>(mode.size()),mode.data(),static_cast<long long>(frame),channel,
                    static_cast<double>(actual),static_cast<double>(a+b));
                throw std::runtime_error("continued paged raw run's exact stereo oracle");
            }
        }
    }
    std::printf("Timed new Complex with saved No Stop %.*s: B run %llu, live gain %.1f, physical Stop %lld, receipt %zu, exact stereo\n",
        static_cast<int>(mode.size()),mode.data(),static_cast<unsigned long long>(old[1].run),
        idle ? 0.0 : changedCell ? 1.0 : 0.5,static_cast<long long>(idle ? -1 : bStop+savedDelay),playback.sceneCount);
}

// Keep the actual source worker parked between its request and page fill.
struct MixerReblockColdPage {
    static void afterSnapshot(void* context,std::int64_t firstPage) noexcept {
        auto& self=*static_cast<MixerReblockColdPage*>(context);
        if (firstPage<0 || !self.armed.exchange(false)) return;
        self.entered.release();
        self.proceed.acquire();
    }
    void unblock(LaunchWarpSource& source) noexcept {
        ClipPlayback::setWarpRequestSnapshotProbeForTest(source,nullptr);
        if (!released.exchange(true)) proceed.release();
    }
    std::atomic_bool armed{true},released{false};
    std::binary_semaphore entered{0},proceed{0};
    const ClipPlayback::RequestSnapshotProbeForTest probe{this,afterSnapshot};
};

struct WidthRebuildBarrier {
    static bool initialize(void* context, std::size_t) noexcept {
        auto& self = *static_cast<WidthRebuildBarrier*>(context);
        if (!self.armed.exchange(false)) return true;
        self.preparing.release();
        return self.intermediateRendered.try_acquire_for(std::chrono::seconds(10));
    }

    std::atomic_bool armed{false};
    std::binary_semaphore preparing{0};
    std::binary_semaphore intermediateRendered{0};
};

void exerciseFractionalNativeContinuation(std::string_view mode,bool mixerCompensated = false,
                                         std::optional<Precision> resumedWidth = {},bool firstPausedWidth = false) {
    constexpr Clock clock{90709,127,143,true};
    const bool earlyLocate = mode=="reblock-early-locate";
    const bool earlyCancel = mode=="reblock-early-cancel";
    const bool earlyLag = mode=="reblock-early-lag";
    const bool earlyPlay = mode=="reblock-early" || mode=="reblock-early-stop" || earlyLocate || earlyCancel || earlyLag;
    const bool capacityFirstCold = mode == "capacity-first-cold-stop";
    const bool capacityFirst = mode == "capacity-first" || capacityFirstCold;
    const bool reblockCold = mode=="reblock-cold" || earlyPlay || capacityFirstCold;
    const bool reblock = mode=="reblock" || mode=="reblock-stop" || mode=="reblock-no-history" || reblockCold || capacityFirst;
    const bool reblockStop = mode=="reblock-stop" || mode=="reblock-early-stop" || capacityFirstCold;
    const bool widthChange = resumedWidth.has_value();
    const bool combined = reblock && widthChange;
    const bool formatChange = widthChange || reblock;
    const auto nativeBlockFrames = capacityFirst ? 193 : 127;
    const auto adoptFrames = reblock ? nativeBlockFrames : blockFrames;
    const bool interveningRefresh = mode == "intervening-refresh";
    const bool interveningRebuild = mode == "intervening-rebuild" || interveningRefresh;
    const auto sourceWidth = resumedWidth == Precision::Float32 ? Precision::Float64 : Precision::Float32;
    const bool warm = mode == "warm" || formatChange;
    const bool cold = mode == "cold";
    const bool stop = mode == "stop";
    const bool back = mode == "back";
    const bool idle = mode == "idle";
    const bool atEnd = mode == "end-at-cut";
    const bool wrongRoute = mode == "wrong-route";
    const bool disabledHistory = mode == "disabled-history" || mode == "reblock-no-history";
    const bool disableWidthHistory = formatChange && disabledHistory;
    const auto delay = mixerCompensated ? savedDelay : 0;
    constexpr auto cut = clock.cut;
    constexpr auto startB = cut-8000;
    constexpr auto gainAt = startB+blockFrames;
    constexpr auto holdAt = cut+blockFrames;
    const auto pauseFrames = formatChange ? (earlyPlay ? 1 : 2)*adoptFrames : 0;
    const auto resumeAt = holdAt+pauseFrames;
    const auto widthAdoptsAt = holdAt+(firstPausedWidth || reblock ? 0 : blockFrames);
    const auto actualAdoptsAt = widthAdoptsAt + ((earlyPlay || (combined && reblockCold)) ? adoptFrames : 0);
    const auto pulse = formatChange ? actualAdoptsAt-delay+17 : cut-39;
    const auto pulseFrame = starts[1]+pulse-startB;
    const auto startA = cut-(cold ? 7500 : 2000);
    const auto endB = cut+(atEnd ? 0 : 2*blockFrames);
    const auto phase = cold ? 1906905 : 508508;
    const auto placementEnd = cold ? 245167 : fractionalEnd;
    const auto finish = reblockStop ? retainedStop+pauseFrames+blockFrames : warm ? fractionalEnd+pauseFrames+blockFrames : (cold ? 2*cut : cut)+3*blockFrames+delay;
    constexpr auto extent = 8 * textproj::kPPQ;
    constexpr std::array markers{WarpMarker{0,0},WarpMarker{mediaFrames,10*textproj::kPPQ}};
    const auto name = !widthChange || disableWidthHistory || interveningRebuild ? mode.data() : resumedWidth == Precision::Float64
        ? (firstPausedWidth ? "first_pause_32_to_64" : "hold_32_to_64")
        : (firstPausedWidth ? "first_pause_64_to_32" : "hold_64_to_32");
    test::TempDirectory folder{mixerCompensated ? "timed_mixer_native_no_stop" : "timed_fractional_native_no_stop",name};
    auto store = persistedProject(folder,clock,true,delay,pulseFrame,false,-1,RawScenePeer::NoStop);
    {
        auto& db = store->db();
        SQLite::Transaction write(db);
        db.exec("DELETE FROM clip_playback_details WHERE clip_id IN (101,102);"
                "UPDATE clip_launch SET ram_mode=0 WHERE clip_id=201;");
        if (wrongRoute) db.exec("UPDATE mixer_strip SET track_id=2 WHERE track_id=1");
        SQLite::Statement length(db,"UPDATE clips SET time_base=0,pos_ns=NULL,length_ns=NULL,pos_ticks=0,"
                                    "length_ticks=? WHERE id IN (101,102)");
        length.bind(1,extent);
        length.exec();
        const auto map = audio::writeWarpMap(markers,mediaFrames);
        require(static_cast<bool>(map),"encode the known linear Re-Pitch mapping");
        SQLite::Statement warp(db,"UPDATE audio_clips SET warp_enabled=1,warp_mode='re-pitch',warp_markers=?"
                                  " WHERE clip_id IN (101,102)");
        warp.bind(1,map.bytes.data(),static_cast<int>(map.bytes.size()));
        warp.exec();
        const auto duration = (endB-startB)*1'000'000'000/rate;
        SQLite::Statement rawLength(db,"UPDATE clips SET length_ns=? WHERE id=201");
        rawLength.bind(1,duration);
        rawLength.exec();
        SQLite::Statement rawEnd(db,"UPDATE clip_playback_details SET source_end_ns=content_offset_ns+? WHERE clip_id=201");
        rawEnd.bind(1,duration);
        rawEnd.exec();
        write.commit();
    }
    store.reset();
    StoreError error{};
    store = Store::open(folder.path()/"song.adi",error);
    require(static_cast<bool>(store),"reopen the bounded native target and saved raw No Stop");
    WidthRebuildBarrier barrier;
    MixerReblockColdPage coldPage;
    Session session;
    session.graph().setFadeFrames(0);
    if (interveningRebuild)
        require(session.setParallelRendering(1,1,2,WidthRebuildBarrier::initialize,&barrier),
                "install the render worker initializer before loading the unchanged two-track project");
    if (!session.load(*store,{},SessionSpec{2,rate,blockFrames,sourceWidth})) throw std::runtime_error(session.error());
    require(session.problems().empty() && session.graph().currentGraph()->latencySamples()==delay &&
            (!mixerCompensated || compensatedTrack(*session.graph().current())==(wrongRoute ? 1 : 2)),
            "the adopted graph has the exact saved latency and delayed route");
    session.transport().play();
    std::vector<float> left(static_cast<std::size_t>(finish)),right(left.size());
    Playback playback{session,left,clock,right};
    device::DeviceCore core;
    SceneDeviceProbe deviceProbe(playback);
    struct CloseDevice {
        device::DeviceCore& core;
        ~CloseDevice() { if (core.isOpen()) core.close(); }
    } closeDevice{core};
    if (reblock) {
        playback.core = &core;
        require(core.open(deviceProbe,rate,blockFrames,blockFrames,SceneDeviceProbe::formatReady).opened &&
                session.deviceFormatReady(rate,blockFrames),"open real DeviceCore with the complete prior capacity");
    }
    std::vector<double> left64,right64;
    if (widthChange) {
        left64.resize(left.size(),-2.0);
        right64.resize(right.size(),-2.0);
        playback.wideLeft = left64;
        playback.wideRight = right64;
    }
    const auto heard = [&](std::int64_t sample, Precision width) {
        const auto at = static_cast<std::size_t>(sample);
        return width == Precision::Float64 ? std::array{left64[at],right64[at]} :
            std::array<double,2>{left[at],right[at]};
    };
    const auto allocations = test::sceneClockCallbackAllocations();
    const auto reads = audio::callbackFileIo.load();
    if (!idle) {
        playback.through(startB);
        startSource(*store,session,1);
        playback.pacePaged = true;
        playback.through(gainAt);
        const auto run = trackStates(session)[1].run;
        require(run && session.postLaunchClipGainEdit({2,clips[1],session.launchIncarnation(),run,0.5f,ClipUpdateRate::None}),
                "apply half gain to the active raw run before the Scene");
    }
    playback.through(startA);
    startSource(*store,session,0);
    playback.through(clock.prepareAt());
    const auto old = trackStates(session);
    const auto* adopted = session.graph().adoptedTransportState();
    const auto history = session.graph().stats().historyCarried;
    const auto priorEdges = idle ? 1u : 2u;
    require(old[0].clip==clips[0] && old[0].run && old[1].clip==(idle ? 0 : clips[1]) && (old[1].run==0)==idle &&
            playback.transitionCount==priorEdges && playback.transitions[priorEdges-1].sample==startA,
            "the driver owns the independent raw state and the known native origin");
    {
        const auto before = session.beginRender();
        require(before.sampleAtTick(bar)==cut && before.tickAtSample(cut)==bar+86,
                "the old clock places the authored Scene on the exact rounded sample");
    }
    const bool staged = session.prepareSceneLaunch(*store,20,bar);
    if (wrongRoute) {
        require(!staged,"a saved negative strip on the raw track cannot type the native continuation");
        playback.through(cut);
        playback.through(cut+blockFrames);
        const auto after = trackStates(session);
        const auto at = static_cast<std::size_t>(pulse);
        require(playback.crossed && playback.sceneCount==0 && playback.transitionCount==priorEdges &&
                after[0].run==old[0].run && after[1].run==old[1].run &&
                session.graph().adoptedTransportState()==adopted && session.graph().renderedLatency()==delay &&
                session.graph().stats().historyCarried==history && session.beginRender().bpmAtTick(bar)==clock.before,
                "the same latency on the wrong saved route leaves both old runs and clock");
        require(left[at]==(signal(1,pulseFrame)+dryImpulse[0])*0.5f &&
                right[at]==(rightSignal(1,pulseFrame)+dryImpulse[1])*0.5f,
                "the raw half-gain pulse is direct when the native route has the delay");
        std::printf("Mixer fractional native with paged No Stop wrong route: %d frames, direct raw stereo pulse, no receipt\n",delay);
        return;
    }
    if (!staged) throw std::runtime_error("native No Stop owner admission: "+session.error());
    const auto origin = mixerCompensated ? TimedSceneLatency::Origin::Mixer : TimedSceneLatency::Origin::None;
    auto pending = TimedSceneOverlayTestAccess::pending(session,cut,bar+extent-phase,origin);
    require(pending.bank && pending.adoptedBank && pending.sceneSample==cut && pending.cutTick==bar+96 &&
            session.graph().adoptedTransportState()==adopted,"the candidate retains the exact old and new forward clocks");
    require(session.graph().currentGraph()->latencySamples()==delay &&
            (!mixerCompensated || compensatedTrack(*session.graph().current())==2),
            "the candidate retains the adopted dry route at the same total latency");
    const auto* target = pending.bank->clip(clips[2]);
    const auto* beforeB = pending.adoptedBank->clip(clips[1]);
    const auto* afterB = pending.bank->clip(clips[1]);
    require(target && target->warpPageReader() && !target->warpPageReader()->wholeSourceFitsPageCache() &&
            beforeB && afterB && beforeB->pageReader() && beforeB->pageReader()==afterB->pageReader(),
            "the actual pending banks declare the bounded native pager and same raw reader");
    auto& native = *target->warpPageReader();
    auto& raw = *afterB->pageReader();
    const auto placement = native.player().launchAtFrame(cut,static_cast<double>(phase),extent);
    require(placement && placement.firstFrame==cut && placement.endFrame==placementEnd &&
            native.player().sourcePhaseAt(placement,cut)==phase,
            "the actual reader places the independently derived phase and exclusive End");
    const auto readyNative = [&](std::int32_t frames) {
        const audio::CallbackScope callback;
        if (!native.reserveCue({placement,cut},frames,{})) return false;
        native.releaseCue();
        return true;
    };
    require(readyNative(1) && readyNative(blockFrames)==!cold,
            "only the required next page of the real candidate is cold in that control");
    if (!idle && !atEnd) {
        const audio::CallbackScope callback;
        require(raw.reserveCue(clips[1],starts[1]+8000,blockFrames,false,false),"lease the exact live B suffix");
        raw.releaseCue(clips[1]);
    }
    playback.through(cut);
    if (disabledHistory && !formatChange) session.graph().setKeepHistory(false);
    if (stop) {
        OpRequest request;
        request.opType="session.stopTrack";
        request.payload={{"track",2},{"incarnation",session.launchIncarnation()}};
        require(OpJournal(*store).commit(request).ok,"post the tied old-clock raw Stop");
    } else if (back) {
        LaunchRequest request;
        request.kind=LaunchRequestKind::BackToArrangement;
        request.incarnation=session.launchIncarnation();
        request.track=1;
        require(session.postLaunchGesture({&request,1}),"post tied native Back before the claim");
    }
    playback.through(cut+blockFrames);
    const auto after = trackStates(session);
    const bool edgeAtCut = warm || stop || back || atEnd;
    require(playback.crossed && playback.openCrossingBpm==clock.before && playback.sceneCount==(warm ? 1u : 0u) &&
            playback.transitionCount==priorEdges+edgeAtCut &&
            session.beginRender().bpmAtTick(bar)==(warm ? clock.after : clock.before) &&
            session.graph().renderedLatency()==delay &&
            (!mixerCompensated || session.graph().stats().historyCarried-history==(warm ? 2u : 0u)),
            "only the complete two-reader transaction performs the timed Scene");
    if (disabledHistory && !formatChange) session.graph().setKeepHistory(true);
    if (edgeAtCut) {
        const auto& edge = playback.transitions[priorEdges];
        const auto track = warm || back ? 1 : 2;
        require(edge.track==track && edge.oldRun==old[static_cast<std::size_t>(track-1)].run &&
                edge.newClip==(warm ? clips[2] : 0) && edge.sample==cut && edge.arrangement==back,
                "the inherited Start or independent old-clock edge occurs exactly once at the cut");
    }
    if (warm) {
        const auto& scene = playback.scenes[0];
        require(scene.sample==cut && scene.tick==bar && scene.tempoBpm==clock.after &&
                playback.transitions[priorEdges].sourceTick==phase &&
                TimedSceneOverlayTestAccess::leasedNative(session,1,clips[2],after[0].run)==&native,
                "the sole Start owns the actual fractional page reader and authored Scene receipt");
    } else {
        require(session.graph().adoptedTransportState()==adopted && (back ? after[0].run==0 : after[0].run==old[0].run),
                "no declined offer publishes a new native run");
    }
    require(after[1].clip==((stop || atEnd) ? 0 : old[1].clip) &&
            after[1].run==((stop || atEnd) ? 0 : old[1].run),"B keeps its exact clip and run through the decision");
    if (cold) {
        require(!readyNative(blockFrames),"the candidate still misses its actual suffix");
        {
            const audio::CallbackScope callback;
            native.prefetch({placement,cut},{},blockFrames);
        }
        const auto deadline = std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while (!readyNative(blockFrames)) {
            require(std::chrono::steady_clock::now()<deadline,"warm the same refused candidate after rejection");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    audio::WarpRenderPlan plan;
    plan.mode=audio::WarpMode::RePitch;
    plan.sourceFrames=mediaFrames;
    const audio::StreamingWarp reference(plan,markers,rate,2);
    struct FixedClock { double origin, step; };
    constexpr FixedClock beforeClock{0,127.0*textproj::kPPQ/(60.0*rate)};
    constexpr FixedClock afterClock{508508,143.0*textproj::kPPQ/(60.0*rate)};
    std::size_t nativeClip = 0;
    const audio::WarpStreamInput input{&nativeClip,[](void* opaque,std::int64_t source,std::uint16_t channel) noexcept {
        const auto clip = *static_cast<const std::size_t*>(opaque);
        return channel==0 ? signal(clip,source) : rightSignal(clip,source);
    }};
    const auto expectedAt = [&](std::int64_t frame) {
        const auto logical = frame-(formatChange && frame>=resumeAt ? pauseFrames : 0);
        const bool paused = formatChange && frame>=holdAt && frame<resumeAt;
        const bool switched = warm && logical>=cut;
        nativeClip = switched ? 2u : 0u;
        const audio::WarpStreamClock warpClock{switched ? &afterClock : &beforeClock,
            [](const void* data,double output) noexcept {
                const auto& projection = *static_cast<const FixedClock*>(data);
                return projection.origin+output*projection.step;
            },[](const void* data,double tick) noexcept {
                const auto& projection = *static_cast<const FixedClock*>(data);
                return (tick-projection.origin)/projection.step;
            }};
        std::array<float,2> nativePcm{};
        if (!paused && logical>=startA && !(back && logical>=cut) && (!warm || logical<(reblockStop ? retainedStop : fractionalEnd)))
            require(reference.renderFrame(logical-(switched ? cut : startA),input,warpClock,nativePcm),
                    "independently render the exact source phase");
        std::array<double,2> expected{nativePcm[0],nativePcm[1]};
        const auto rawInput = frame-delay;
        const auto rawFrame = rawInput-(formatChange && rawInput>=resumeAt ? pauseFrames : 0);
        const bool rawPaused = formatChange && rawInput>=holdAt && rawInput<resumeAt;
        if (!rawPaused && !idle && rawFrame>=startB && rawFrame<(stop ? cut : endB)) {
            const auto source = starts[1]+rawFrame-startB;
            const auto gain = rawFrame>=gainAt ? 0.5f : 1.0f;
            expected[0]+=(signal(1,source)+(rawFrame==pulse ? dryImpulse[0] : 0.0f))*gain;
            expected[1]+=(rightSignal(1,source)+(rawFrame==pulse ? dryImpulse[1] : 0.0f))*gain;
        }
        const auto renderWidth = resumedWidth && frame>=actualAdoptsAt ? *resumedWidth : sourceWidth;
        if (renderWidth==Precision::Float32)
            for (auto& sample : expected) sample = static_cast<float>(sample);
        return expected;
    };
    const auto verify = [&](std::int64_t first,std::int64_t last) {
        for (auto frame=first;frame<last;++frame) {
            const auto precision = resumedWidth && frame>=actualAdoptsAt ? *resumedWidth : sourceWidth;
            require(heard(frame,precision)==expectedAt(frame),
                    "independent stereo agrees at the cut, physical raw End and native End");
        }
    };
    bool retainedNativeClean = false;
    if (formatChange) {
        const auto run = after[0].run;
        const auto targetWidth = resumedWidth.value_or(sourceWidth);
        const auto* historical = TimedSceneOverlayTestAccess::declaredBank(session,cut-1);
        const auto* activeBank = TimedSceneOverlayTestAccess::declaredBank(session,holdAt);
        require(historical && activeBank && activeBank != historical,"the old adopted timing exposes its actual historical source bank");
        const auto leased = [&] { return TimedSceneOverlayTestAccess::leasedNative(session,1,clips[2],run); };
        const auto* originalReader = leased();
        const auto* playingState = session.graph().adoptedTransportState();
        require(originalReader==&native && playingState && playingState==session.graph().currentTransportState() &&
                session.graph().current()->graph().precision()==sourceWidth &&
                compensatedTrack(*session.graph().current())==2 && session.transport().position()==holdAt &&
                after[0].remainingSamples==fractionalEnd-holdAt && after[1].remainingSamples==endB-holdAt,
                "pause both adopted runs after one native suffix on the original mixer width");
        session.transport().play(false);
        if (!firstPausedWidth && !interveningRebuild && !reblock) playback.through(widthAdoptsAt);
        const auto heldRevision = session.transport().revision();
        const auto held = trackStates(session);
        const auto swaps = session.graph().stats().swaps;
        const auto carried = session.graph().stats().historyCarried;
        auto coldWindow = reblockCold ? TimedSceneOverlayTestAccess::coolLeasedNativeWindow(
            session,1,clips[2],run,nativeBlockFrames) : std::nullopt;
        struct Unblock {
            MixerReblockColdPage& page;
            LaunchWarpSource* source;
            ~Unblock() { if (source) page.unblock(*source); }
        } unblock{coldPage,coldWindow ? &coldWindow->reader : nullptr};
        if (reblockCold) {
            require(coldWindow && !coldWindow->ready(nativeBlockFrames) && !coldWindow->reader.readErrors(),
                    "remove the actual old native pages needed by the next smaller callback");
            ClipPlayback::setWarpRequestSnapshotProbeForTest(coldWindow->reader,&coldPage.probe);
        }
        require(playback.first==(interveningRebuild ? holdAt : widthAdoptsAt) &&
                session.graph().adoptedTransportState()==playingState && !session.transport().playing() &&
                held[0].run==run && held[1].run==old[1].run,
                "the normal pause keeps the original mixer graph and runs up to the width publication");
        if (interveningRebuild) {
            const bool publishedIntermediate = interveningRefresh ? session.refresh(*store) : session.rebuild();
            require(publishedIntermediate, "publish the intermediate same-width graph");
            const auto* rebuilt = session.graph().currentTransportState();
            require(rebuilt && rebuilt != playingState && session.graph().adoptedTransportState()==playingState &&
                    session.graph().currentGraph()->renderWorkerCount()==1 &&
                    session.graph().currentGraph()->precision()==sourceWidth,
                    "the same-width graph waits for its first driver callback");
            std::exception_ptr callbackError;
            bool renderedIntermediate = false;
            std::jthread driver([&] {
                if (!barrier.preparing.try_acquire_for(std::chrono::seconds(10))) return;
                try {
                    playback.through(widthAdoptsAt);
                    require(session.graph().adoptedTransportState()==rebuilt &&
                            session.graph().stats().swaps==swaps+1 &&
                            session.graph().stats().historyCarried==carried+2 && leased()==originalReader,
                            "the intermediate graph adopts both rings and keeps the native lease");
                    renderedIntermediate = true;
                } catch (...) {
                    callbackError = std::current_exception();
                }
                barrier.intermediateRendered.release();
            });
            barrier.armed.store(true);
            const bool preparedWidth = session.setPrecision(*resumedWidth);
            driver.join();
            if (callbackError) std::rethrow_exception(callbackError);
            require(preparedWidth && renderedIntermediate &&
                    TimedSceneOverlayTestAccess::widthCapturedEarlierGeneration(
                        playingState,rebuilt,session.graph().currentTransportState(),interveningRefresh),
                    "the precision candidate qualifies only a known pending generation of the same loaded sources");
        } else if (reblock) {
            const GraphTransportState* widthCandidate = nullptr;
            if (combined && !capacityFirst) {
                require(session.setPrecision(targetWidth),"publish the target width before the negotiated DeviceCore prepare");
                widthCandidate=session.graph().currentTransportState();
                require(widthCandidate!=playingState && session.graph().adoptedTransportState()==playingState &&
                        session.graph().stats().swaps==swaps && core.streamTime()==holdAt,
                        "only the final combined format candidate will receive a physical callback");
            }
            const auto changed = core.changeBlockSize(rate,128,nativeBlockFrames);
            require(changed.opened && changed.sizeMismatch() && core.granted()==nativeBlockFrames &&
                    core.reconfigurations()==1 && core.streamTime()==holdAt &&
                    session.deviceFormatReady(rate,nativeBlockFrames),
                    "the actual negotiated smaller capacity publishes with a continuous physical clock");
            if (capacityFirst) {
                widthCandidate = session.graph().currentTransportState();
                require(widthCandidate && widthCandidate != playingState &&
                        session.graph().adoptedTransportState() == playingState && session.graph().stats().swaps == swaps &&
                        session.graph().current()->graph().precision() == sourceWidth &&
                        TimedSceneOverlayTestAccess::declaredBank(session,cut-1) == historical &&
                        TimedSceneOverlayTestAccess::declaredBank(session,holdAt) == activeBank &&
                        core.streamTime() == holdAt && session.transport().revision() == heldRevision,
                        "the physical shrink publishes both original banks before either candidate renders");
                require(session.setPrecision(targetWidth) && session.deviceFormatReady(rate,nativeBlockFrames) &&
                        core.streamTime() == holdAt && session.graph().stats().swaps == swaps,
                        "publish the opposite width without a callback adopting the smaller same-width graph");
                std::printf("capacity-first owner proof: Float%u/257 to Float%u/%d, both banks %d, adopted old %d\n",
                            static_cast<unsigned>(sourceWidth),static_cast<unsigned>(targetWidth),nativeBlockFrames,
                            TimedSceneOverlayTestAccess::declaredBank(session,cut-1) == historical &&
                            TimedSceneOverlayTestAccess::declaredBank(session,holdAt) == activeBank,
                            session.graph().adoptedTransportState() == playingState);
            }
            require(TimedSceneOverlayTestAccess::declaredBank(session,cut-1)==historical &&
                    (combined || TimedSceneOverlayTestAccess::declaredBank(session,holdAt)==activeBank),
                    "the smaller graph retains its historical source bank");
            if (combined)
                require(session.graph().currentTransportState()!=widthCandidate &&
                        session.graph().adoptedTransportState()==playingState,
                        "the final width and grant are queued against the actually adopted graph");
            playback.sliceFrames = nativeBlockFrames;
        } else {
            require(session.refresh(*store) && session.setPrecision(*resumedWidth),
                    "publish the other width at the held transport sample");
        }
        const auto* freshReader = TimedSceneOverlayTestAccess::declaredNative(session,holdAt,clips[2]);
        const auto* freshRaw = TimedSceneOverlayTestAccess::declaredClip(session,holdAt,clips[1]);
        require(freshReader && (reblock ? combined || freshReader==originalReader : interveningRebuild || freshReader!=originalReader) &&
                freshRaw && (reblock || freshRaw->pageReader()==&raw) &&
                compensatedTrack(*session.graph().current())==2 &&
                session.graph().current()->graph().precision()==targetWidth,
                "the other width keeps the route and both declared sources");
        if (disableWidthHistory) session.graph().setKeepHistory(false);
        if (firstPausedWidth) playback.numOut = 4;
        playback.through(widthAdoptsAt+adoptFrames);
        if (combined)
            std::printf("combined first physical Float%u/%d, swaps %llu, history %llu, phase lease %d, raw reader %d\n",
                        static_cast<unsigned>(playback.selectedWidth),playback.selectedCapacity,
                        static_cast<unsigned long long>(session.graph().stats().swaps-swaps),
                        static_cast<unsigned long long>(session.graph().stats().historyCarried-carried),
                        leased()==originalReader,freshRaw->pageReader()==&raw);
        if (coldWindow) {
            if (combined) {
                require(playback.selectedWidth==sourceWidth && playback.selectedCapacity==blockFrames &&
                        heard(widthAdoptsAt+17,sourceWidth)==expectedAt(widthAdoptsAt+17),
                        "the original width and 257-frame graph render signed dry PCM during physical cold refusal");
            }
            require(coldPage.entered.try_acquire_for(std::chrono::seconds(2)) &&
                    !coldWindow->ready(adoptFrames) && !coldWindow->reader.readErrors() &&
                    session.graph().adoptedTransportState()==playingState &&
                    leased()==originalReader &&
                    session.graph().stats().swaps==swaps && session.graph().stats().historyCarried==carried &&
                    session.transport().position()==holdAt && core.streamTime()==holdAt+adoptFrames,
                    "the actual cold reader vetoes adoption while the previous graph serves the smaller physical block");
            if (earlyLag) {
                const auto previousMisses = originalReader->underrunSamples();
                session.transport().play();
                playback.through(resumeAt+adoptFrames);
                require(!coldWindow->ready(adoptFrames) && originalReader->underrunSamples()>previousMisses &&
                        session.graph().adoptedTransportState()==playingState && leased()==originalReader &&
                        session.graph().stats().swaps==swaps && session.graph().stats().historyCarried==carried &&
                        session.transport().position()==holdAt+adoptFrames && core.streamTime()==resumeAt+adoptFrames,
                        "Play before the actual refill leaves the old graph running and measures its cold miss");
                // Demand the actual next aperture. An expired retry cannot
                // follow this now-advanced playing clock.
                coldWindow->window.first += adoptFrames;
                coldWindow->reader.prefetch(coldWindow->window,{},adoptFrames);
            }
            coldPage.unblock(coldWindow->reader);
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            while (!coldWindow->ready(adoptFrames)) {
                require(std::chrono::steady_clock::now()<deadline,"refill the old native reader at the unchanged hold");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (earlyPlay) {
                if (earlyLocate) session.transport().locate(holdAt);
                if (earlyCancel) {
                    session.transport().play();
                    session.transport().play(false);
                }
                if (reblockStop) {
                    LaunchRequest stopRequest;
                    stopRequest.kind = LaunchRequestKind::StopTrack;
                    stopRequest.track = 1;
                    stopRequest.incarnation = session.launchIncarnation();
                    require(session.postLaunchGesture({&stopRequest,1}),"queue the native Stop before the immediate Play");
                }
                session.transport().play();
                playback.through(resumeAt+(earlyLag ? 2 : 1)*adoptFrames);
                if (earlyLocate || earlyCancel || earlyLag) {
                    require(!leased() && freshRaw->pageReader()==&raw &&
                            session.graph().adoptedTransportState()!=playingState &&
                            session.graph().adoptedTransportState()==session.graph().currentTransportState() &&
                            session.graph().stats().swaps==swaps+1 && session.graph().stats().historyCarried==carried+2 &&
                            session.graph().renderedLatency()==delay && playback.transitionCount==priorEdges+1 &&
                            playback.sceneCount==1 &&
                            session.transport().position()==holdAt+(earlyLag ? 2 : 1)*adoptFrames &&
                            core.streamTime()==resumeAt+(earlyLag ? 2 : 1)*adoptFrames,
                            "an interrupted or advanced Play cannot reuse the exact paused native authorization");
                    std::printf("expired mixer reblock authorization: %.*s, same raw reader, no replay, timeline %lld, stream %lld\n",
                                static_cast<int>(mode.size()),mode.data(),
                                static_cast<long long>(session.transport().position()),static_cast<long long>(core.streamTime()));
                    return;
                }
            } else {
                playback.through(resumeAt);
            }
            std::printf("cold mixer reblock: older graph served %d frames before the real page refill; early Play=%d\n",
                        adoptFrames,earlyPlay);
        }
        const auto* widthState = session.graph().adoptedTransportState();
        const auto widthHeld = trackStates(session);
        require(widthState && widthState!=playingState && widthState==session.graph().currentTransportState() &&
                session.graph().current()->graph().precision()==targetWidth &&
                compensatedTrack(*session.graph().current())==2 && session.graph().renderedLatency()==delay &&
                session.graph().stats().swaps==swaps+(interveningRebuild ? 2u : 1u) &&
                session.transport().playing()==earlyPlay && session.spec().channels==2 &&
                session.transport().position()==holdAt+(earlyPlay ? adoptFrames : 0) &&
                session.transport().revision()==heldRevision+static_cast<unsigned>(earlyPlay) &&
                playback.transitionCount==priorEdges+1 && playback.sceneCount==1,
                "one physical width adoption keeps the paused mixer clock and route");
        const auto pulseAt = pulse+delay;
        const std::array<double,2> expectedPulse{
            (signal(1,pulseFrame)+dryImpulse[0])*0.5f,
            (rightSignal(1,pulseFrame)+dryImpulse[1])*0.5f};
        require(pulseAt==actualAdoptsAt+17 && expectedPulse[0]>0 && expectedPulse[1]<0,
                "the signed raw pulse was queued to the first adopted physical callback");
        if (reblock)
            std::printf("reblock first real block: history %llu, latency %d, pulse %.9f / %.9f, native %d, raw reader %d, cap %d, stream %lld\n",
                        static_cast<unsigned long long>(session.graph().stats().historyCarried-carried),session.graph().renderedLatency(),
                        heard(pulseAt,targetWidth)[0],heard(pulseAt,targetWidth)[1],leased()==originalReader,
                        freshRaw->pageReader()==&raw,core.granted(),static_cast<long long>(core.streamTime()));
        if (combined)
            require(playback.selectedWidth==targetWidth && playback.selectedCapacity==adoptFrames,
                    "the actual adopted physical graph has the requested opposite width and smaller grant");
        if (disableWidthHistory) {
            require(session.graph().stats().historyCarried==carried &&
                    heard(pulseAt,targetWidth)==std::array{0.0,0.0} && !leased(),
                    "disabling history before adoption transfers neither the queued pulse nor the native lease");
            session.graph().setKeepHistory(true);
            std::printf("Mixer native paused width with history disabled: no transferred stereo pulse\n");
            return;
        }
        const auto expectedOutput = earlyPlay ? expectedAt(pulseAt) : expectedPulse;
        if (earlyPlay) {
            const auto first = heard(resumeAt,targetWidth);
            const auto expectedFirst = expectedAt(resumeAt);
            std::printf("first resumed full stereo actual %.9f / %.9f, expected %.9f / %.9f, pulse match %d\n",
                        first[0],first[1],expectedFirst[0],expectedFirst[1],heard(pulseAt,targetWidth)==expectedOutput);
        }
        require(session.graph().stats().historyCarried==carried+(interveningRebuild ? 4u : 2u) &&
                heard(pulseAt,targetWidth)==expectedOutput,
                "the original signed dry pulse is copied to its exact physical sample at the new width");
        for (std::size_t track=0;track<held.size();++track)
            require(widthHeld[track].clip==held[track].clip && widthHeld[track].run==held[track].run &&
                    (earlyPlay ? widthHeld[track].sourceTick>=held[track].sourceTick :
                                 widthHeld[track].sourceTick==held[track].sourceTick) &&
                    widthHeld[track].remainingSamples==held[track].remainingSamples-(earlyPlay ? adoptFrames : 0),
                    "paused width adoption preserves both original run identities and phases");
        if (firstPausedWidth)
            std::printf("Mixer first paused Float%u to Float%u: two histories, signed B pulse at %lld, four hardware outputs\n",
                        static_cast<unsigned>(sourceWidth),static_cast<unsigned>(targetWidth),static_cast<long long>(pulseAt));
        if (interveningRebuild)
            std::printf("Mixer format after intervening rebuild: two adoptions, four histories, signed B pulse at %lld\n",
                        static_cast<long long>(pulseAt));
        if (interveningRefresh) {
            require(!leased(),"an intervening source replacement is outside the owner's width qualification");
            std::printf("Mixer format after intervening source refresh: original lease excluded at sample %lld\n",
                        static_cast<long long>(pulseAt));
            return;
        }
        require(leased()==originalReader,"the mixer format adoption keeps the original fractional native lease");
        if (earlyPlay) verify(resumeAt,resumeAt+adoptFrames);
        require(!reblock || freshRaw->pageReader()==&raw,
                "the smaller receiving bank retains the actual raw pager and its old live gain");
        if (combined)
            require(freshReader==originalReader && TimedSceneOverlayTestAccess::declaredBank(session,holdAt)==activeBank,
                    "the actual adopted graph keeps both original opened banks");
        pending.bank.reset();
        pending.adoptedBank.reset();
        (void)session.graph().collect();
        require(leased()==originalReader,"the driver owns the original fractional reader after graph collection");
        if (!earlyPlay) {
            playback.through(resumeAt);
            session.transport().play();
            playback.through(resumeAt+adoptFrames);
        }
        require(leased()==originalReader && trackStates(session)[0].run==run,
                "resume keeps the original native reader and run");
        if (reblockStop && !earlyPlay) {
            LaunchRequest request;
            request.kind = LaunchRequestKind::StopTrack;
            request.track = 1;
            request.incarnation = session.launchIncarnation();
            require(session.postLaunchGesture({&request,1}),"post explicit native Stop after the first resumed small block");
        }
        playback.through((reblockStop ? retainedStop : fractionalEnd)+pauseFrames-1);
        const auto* retained = leased();
        const auto last = trackStates(session)[0];
        require(retained==originalReader && last.run==run && (reblockStop ? session.transport().position()==retainedStop-1 : last.remainingSamples==1),
                "the original fractional reader reaches the last admitted native sample");
        retainedNativeClean = retained->underrunSamples()==0 && !retained->readErrors();
        std::printf("Mixer native paused Float%u to Float%u: signed B pulse at %lld, original A reader through resume\n",
                    static_cast<unsigned>(sourceWidth),static_cast<unsigned>(targetWidth),static_cast<long long>(pulseAt));
    }
    if (!warm) require(session.refresh(*store),"reconcile the refused native ticket");
    playback.through(finish);
    if (!idle && !stop && !atEnd) {
        const auto& edge = playback.transitions[priorEdges+(warm || back)];
        require(edge.track==2 && edge.oldRun==old[1].run && edge.newClip==0 && edge.sample==endB,
                "B's old run reaches its exact physical End");
    }
    if (warm) {
        const auto& edge = playback.transitions[priorEdges+2];
        require(edge.track==1 && edge.oldRun==after[0].run && edge.newClip==0 && edge.sample==(reblockStop ? retainedStop : fractionalEnd) &&
                !TimedSceneOverlayTestAccess::leasedNative(session,1,clips[2],after[0].run),
                "the native lease ends with the exact exclusive physical End");
    }
    require(playback.transitionCount==priorEdges+(!idle)+static_cast<unsigned>(back)+2u*warm &&
            playback.sceneCount==(warm ? 1u : 0u) &&
            (formatChange ? retainedNativeClean : native.underrunSamples()==0) && raw.underrunSamples()==0 &&
            test::sceneClockCallbackAllocations()==allocations && audio::callbackFileIo.load()==reads,
            "no replay, extra track action, underrun, callback allocation or callback read");

    verify(startB,formatChange ? endB+pauseFrames+delay+blockFrames : cut+3*blockFrames+delay);
    if (warm && !reblockStop) {
        verify(cut+47500+pauseFrames,cut+47512+pauseFrames);
        verify(fractionalEnd-2+pauseFrames,finish);
    } else if (reblockStop) {
        const auto stopAt = retainedStop + pauseFrames;
        verify(stopAt-2,stopAt+4);
        verify(finish-2,finish);
    } else if (cold) verify(finish-blockFrames,finish);
    if (reblock) {
        require(core.granted()==nativeBlockFrames && core.oversizeRefusals()==0 && core.streamTime()==finish,
                "the complete device grant serves every measured physical callback without oversize refusal");
        std::printf("reblock retained timeline, raw half gain and exact native %s: physical stream %lld, hardware callbacks %lld\n",
                    reblockStop ? "Stop" : "End",static_cast<long long>(core.streamTime()),
                    static_cast<long long>(core.callbacks()));
    }
    std::printf("Fractional native plus paged No Stop %.*s: exact phase %d, End %lld, B run %llu, %zu Scene receipts, delay %d, exact stereo\n",
        static_cast<int>(mode.size()),mode.data(),phase,static_cast<long long>(placementEnd),
        static_cast<unsigned long long>(old[1].run),playback.sceneCount,delay);
}

}  // namespace

namespace adi::test {
void runMixerPausedWidthTests() {
    exerciseFractionalNativeContinuation("warm",true,Precision::Float64);
    exerciseFractionalNativeContinuation("warm",true,Precision::Float32);
    exerciseFractionalNativeContinuation("disabled-history",true,Precision::Float64);
}

void runMixerFirstPausedWidthTests() {
    exerciseFractionalNativeContinuation("warm",true,Precision::Float64,true);
    exerciseFractionalNativeContinuation("warm",true,Precision::Float32,true);
    exerciseFractionalNativeContinuation("disabled-history",true,Precision::Float64,true);
}

void runMixerWidthDuringRebuildTests() {
    exerciseFractionalNativeContinuation("intervening-rebuild",true,Precision::Float64);
    exerciseFractionalNativeContinuation("intervening-refresh",true,Precision::Float64);
}

void checkRawClockBank(const engine::Session& session,std::int64_t sample,double bpm,
                       std::int64_t start,bool physical) {
    const auto* bank=engine::TimedSceneOverlayTestAccess::declaredBank(session,sample);
    require(bank && bank->bpm()==bpm,"inspect the actual published clock bank for the raw one-shot");
    const auto slots=bank->view().slots;
    const auto slot=std::ranges::find(slots,std::int64_t{101},&engine::LaunchSlot::clip);
    const auto* pcm=bank->clip(101);
    if (slot!=slots.end() && pcm) {
        std::printf("Raw Scene bank %.0f at %lld: native/direct/pages %d/%d/%d, PCM extent %llu, "
                    "ticks %lld/%lld, projected %lld/%lld, physical %lld+%lld, expected Start %lld\n",
                    bpm,static_cast<long long>(sample),slot->nativePcmClock,pcm->hasDirectPcm(),pcm->usesPages(),
                    static_cast<unsigned long long>(pcm->frames()),static_cast<long long>(slot->startTick),
                    static_cast<long long>(slot->endTick),static_cast<long long>(pcm->frameForTick(slot->startTick,bpm)),
                    static_cast<long long>(pcm->frameForTick(slot->endTick,bpm)),static_cast<long long>(slot->physicalStartFrame),
                    static_cast<long long>(slot->physicalFrames),static_cast<long long>(start));
    }
    require(slot!=slots.end() && slot->nativePcmClock && pcm && pcm->hasDirectPcm() && !pcm->usesPages() &&
            pcm->frames()==48000 &&
            (physical ? slot->physicalStartFrame==start && slot->physicalFrames==48000-start
                      : slot->physicalStartFrame<0 && slot->physicalFrames==0 &&
                        pcm->frameForTick(slot->startTick,bpm)==start && pcm->frameForTick(slot->endTick,bpm)==48000),
            "the saved raw source uses the expected native Start, End and physical aperture in the published bank");
}

void runTimedRawSceneTests() {
    // These exact witnesses round the old four-second raw window to the
    // inherited tick and compare the independent clock and worker Ends.
    constexpr RoundedComplexCut upWarm{{90709,127,143},17321,16383,4690219,99326,99326,23063126,23063136};
    constexpr RoundedComplexCut downWarm{{89302,129,143},17053,16383,4690359,97919,97919,23062955,23062955};
    exerciseComplexTarget("warm",upWarm);
    exerciseComplexTarget("warm",downWarm);
    exerciseComplexTarget("cold",RoundedComplexCut{{90709,127,143},26545,24575,7035458,136134,136134,23063126,23063136});
    exerciseComplexTarget("cold",RoundedComplexCut{{89302,129,143},26134,24575,7035600,134727,134727,23062955,23062955});
    exerciseComplexTarget("wrong-end",RoundedComplexCut{{90709,127,143},17319,16381,4689711,99327,99328,23063126,23063136});
    exerciseComplexTarget("wrong-end",RoundedComplexCut{{89302,129,143},17052,16383,4690101,97920,97919,23062955,23062955});
    exerciseComplexTarget("stop",upWarm);
    exerciseComplexTarget("back",downWarm);
    for (auto mode : {"warm","cold","stop","back"}) exerciseComplexTarget(mode);
    for (auto mode : {"warm","cold","stop","back"}) exerciseComplexTarget(mode,{},true);
    for (auto mode : {"warm","cold","stop","back","idle","end-at-cut","changed-cell"}) exerciseComplexContinuation(mode);
    for (auto mode : {"warm","cold","stop","back","idle","end-at-cut"}) exerciseFractionalNativeContinuation(mode);
    for (auto mode : {"warm","cold","stop","back","disabled-history","wrong-route"}) exerciseFractionalNativeContinuation(mode,true);
    runMixerPausedWidthTests();
    runMixerFirstPausedWidthTests();
    runMixerWidthDuringRebuildTests();
    for (const auto width : {Precision::Float64,Precision::Float32})
        for (const auto mode : {"capacity-first","capacity-first-cold-stop"})
            exerciseFractionalNativeContinuation(mode,true,width);
    for (const auto mode : {"reblock","reblock-stop","reblock-no-history","reblock-cold"})
        exerciseFractionalNativeContinuation(mode,true);
    for (const auto mode : {"reblock-early","reblock-early-stop","reblock-early-locate",
                            "reblock-early-cancel","reblock-early-lag"})
        exerciseFractionalNativeContinuation(mode,true);
    for (const auto width : {Precision::Float64,Precision::Float32})
        for (const auto mode : {"reblock","reblock-cold","reblock-stop","reblock-no-history","reblock-early"})
            exerciseFractionalNativeContinuation(mode,true,width);
    for (const auto mode : {"warm","opening","cold","stop","cancel","supersede","locate","alternate",
                            "round-up","round-down","cold-up","cold-down","fade","structural","reuse"})
        exercise(mode);
    exerciseTicketBeforeReceipt();
    exerciseIdleSavedStart();
    exerciseExpiredRenderHandle();
    for (const auto mode : {"warm", "cold", "cancel", "disable-history", "other-tap"})
        exerciseMixerPdc(mode);
    exerciseNativeTimedCut();
    exerciseRoundedNativeTimedCut(false);
    exerciseRoundedNativeTimedCut(true);
    exerciseFractionalNativeRun(false);
    exerciseRampedFractionalNativeRun({88969,127,143,true,132},rampFractionalEnd);
    exerciseRampedFractionalNativeRun({88121,127,143,false,132,2*textproj::kPPQ},completedRampFractionalEnd);
    exerciseFractionalNativeRun(true);
    exerciseFractionalNativeRun(true,FractionalProbe::ExplicitStop);
    exerciseFractionalNativeRun(true,FractionalProbe::WarpEdit);
    require(TimedSceneOverlayTestAccess::widthClockComparison(Precision::Float32,Precision::Float64),
            "the upward width-handover comparison rejects a delay, different rate, and different block size");
    exerciseFractionalNativeRun(true,FractionalProbe::PrecisionEnd);
    exerciseFractionalNativeRun(true,FractionalProbe::PrecisionStop);
    exerciseFractionalNativeRun(true,FractionalProbe::PrecisionEnd,Precision::Float32);
    exerciseFractionalNativeRun(true,FractionalProbe::PrecisionStop,Precision::Float32);
    exerciseFractionalNativeRun(true,FractionalProbe::ReblockEnd);
    exerciseFractionalNativeRun(true,FractionalProbe::ReblockStop);
    exerciseFractionalNativeRun(true,FractionalProbe::ReblockCold);
    exerciseFractionalNativeRun(true,FractionalProbe::ReblockColdResume);
    for (const auto probe : {FractionalProbe::WarmShrinkPlay,FractionalProbe::WarmShrinkLocate,
                            FractionalProbe::WarmShrinkCancel,FractionalProbe::WarmShrinkStop,
                            FractionalProbe::WarmShrinkTrackStop,FractionalProbe::WarmShrinkCountIn}) {
        exerciseFractionalNativeRun(true,probe);
        exerciseFractionalNativeRun(true,probe,Precision::Float64,true);
    }
    for (const auto precision : {Precision::Float64,Precision::Float32})
        for (const auto probe : {FractionalProbe::WidthReblockEnd,FractionalProbe::WidthReblockStop,
                                FractionalProbe::WidthReblockCold,FractionalProbe::WidthReblockLarger})
            exerciseFractionalNativeRun(true,probe,precision);
    require(TimedSceneOverlayTestAccess::widthClockComparison(Precision::Float64,Precision::Float32),
            "the downward width-handover comparison rejects a delay, different rate, and different block size");
#if defined(__linux__)
    // The Windows WAV reader does not promise delete-sharing for rename.
    exerciseFractionalNativeRun(true,FractionalProbe::ReplaceAndStop);
#endif
    exerciseIdleNativeTimedCut();
    exerciseMixerPdcNativeCut();
    for (const auto mode : {"warm", "cold", "different-owner", "restore", "active", "transition"})
        exerciseDormantComplexCut(mode);
    exerciseBufferedComplexHistory();
}
} // namespace adi::test
