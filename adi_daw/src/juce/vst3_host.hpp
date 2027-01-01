// SPDX-License-Identifier: GPL-3.0-or-later
//
// VST3 hosting: the adapter that makes one plugin API look like the contract
// in device_model.hpp, and nothing else.
//
// ADR-0041 and ADR-0052: VST3 is the only format hosted today, CLAP is
// mandated next, and a remote AudioGridder device (ADR-0053) after that. All
// three go behind `DeviceInstance`. There is deliberately no Vst3Device with a
// chain, a parameter model or a suspension rule of its own -- those exist once,
// against `engine::Node`, and a plugin reaches them by being one.
//
// WHAT JUCE'S HOST PATH CAN AND CANNOT DO, checked against JUCE 9.0.2's source
// rather than assumed, because ADR-0054 makes one of these load-bearing:
//
//   * Discovery, instantiation, audio, parameters, opaque state, latency and
//     tail all work through `juce::AudioPluginInstance`, and this file uses it
//     for all of them.
//
//   * PER-NOTE EXPRESSION DOES NOT. `processBlock` takes a `juce::MidiBuffer`,
//     and `VST3Common.h`'s `toEventList` iterates exactly that. Three facts
//     from that file settle it: `createNoteOnEvent` sets `e.noteOn.noteId =
//     -1` (and so do noteOff and polyPressure), nothing anywhere constructs a
//     `kNoteExpressionValueEvent`, and an incoming one is converted to `{}`.
//     Since VST3 anchors note expression to a note's `noteId`, a hardcoded -1
//     means it cannot be addressed even if it could be sent. Velocity goes
//     through `normaliseMidiValue`, which is `value / 127.0f`.
//
//     That is exactly the failure ADR-0054 named -- "a single uint8_t in an
//     event struct undoes the mandate" -- sitting in the framework rather than
//     in our code, where every document would still have claimed compliance.
//
//   * THE ROUTE OUT EXISTS AND IS NOT A REWRITE. JUCE 9.0.2 hands a host the
//     raw interface: `AudioPluginInstance::getVST3Client()->getIComponentPtr()`
//     returns `Steinberg::Vst::IComponent*`, from which `IAudioProcessor` and
//     `INoteExpressionController` are a `queryInterface` away. So the event
//     path for instruments becomes ours while discovery, state and parameters
//     stay JUCE's. ADR-0057 records the decision; it is NOT built here, and
//     `supportsNoteExpression()` below reports false rather than letting
//     anything assume otherwise.

#pragma once

#include "juce/device_model.hpp"
#include "adi/plugin_scanner.hpp"
#include "juce/vst3_events.hpp"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace adi::device {

/// Owns the format manager, and owns the fact that only one format is on it.
///
/// ADR-0041 says every other host format is 0 and explicitly so. The CMake
/// definitions say it at compile time; this says it at run time, and
/// `formatNames()` exists so a test can assert it rather than trust the build.
class Vst3Host {
public:
    Vst3Host();

    /// Exactly one entry, "VST3". A second one here means something added a
    /// format behind the build flags.
    [[nodiscard]] std::vector<std::string> formatNames() const;

    /// Where the OS keeps VST3s. Read from JUCE rather than hardcoded.
    [[nodiscard]] juce::FileSearchPath defaultSearchPaths() const;

    /// Blocking owner discovery, always in the dedicated child with quarantine.
    /// Directory enumeration is filesystem-only. No in-process fallback.
    scan::Report scan(const juce::FileSearchPath& paths, juce::KnownPluginList& into,
                      const scan::Config& config = {});
    /// Same boundary for a project's explicit path hint. Replaces `into` only
    /// after a completed scan; failed/cancelled service retains the old list.
    scan::Report scanFile(const juce::String& file, juce::KnownPluginList& into,
                          const scan::Config& config = {});

    /// Instantiate, or return nullptr and set `error`.
    ///
    /// A null return is NOT a failure the caller may treat as "skip this
    /// device" -- ADR-0011 says the device stays in the chain as a bypassed
    /// placeholder. `makeDevice` below does that for you.
    std::unique_ptr<juce::AudioPluginInstance> instantiate(
        const juce::PluginDescription& desc, double sampleRate,
        int blockSize, std::string& error);

    /// The ADR-0011 path, and the one callers should use: a real device when
    /// the plugin loads, a `MissingDevice` carrying the same identity when it
    /// does not. Never null.
    std::unique_ptr<DeviceInstance> makeDevice(const juce::PluginDescription& desc,
                                               double sampleRate, int blockSize,
                                               std::string& error);
    /// The same, with the identity taken from `desc` (the project's saved
    /// spelling of the module, and so its exact uid) and the plug-in loaded
    /// from `module`, the catalogue's real bundle (DF-E76: a symlinked alias
    /// of a bundle is opened as the bundle it names; on Linux the alias's own
    /// name does not name the binary inside).
    std::unique_ptr<DeviceInstance> makeDevice(const juce::PluginDescription& desc,
                                               const juce::PluginDescription& module,
                                               double sampleRate, int blockSize,
                                               std::string& error, std::string_view stableClassId = {});

    [[nodiscard]] juce::AudioPluginFormatManager& formats() noexcept { return formats_; }

private:
    juce::AudioPluginFormatManager formats_;
};

/// Identity as the format records it, so a missing plugin can still be named.
DeviceIdentity identityOf(const juce::PluginDescription& desc);

/// SC-312: a plug-in's MIDI map read from the parameters it declares, for a plug-in whose edit
/// controller the host cannot reach (JUCE keeps a separate controller private: every JUCE-built plug-in,
/// Surge XT among them). JUCE's VST3 wrapper declares its map as parameters named "MIDI CC <channel>|
/// <controller>", controller 0..127 a CC, 128 channel aftertouch, 129 the pitch bend, and its
/// `IMidiMapping` answers exactly that table. Fills every entry the caps do not have yet; true when any
/// was found. Other names are ignored.
bool mapDeclaredMidiControllers(const std::vector<ParamDescriptor>& params, engine::ExpressionCaps& caps);

class Vst3Device;
namespace detail {
ReactivationGate* vst3GateForTesting(Vst3Device&) noexcept;
}

/// One VST3, behind the format-agnostic contract.
class Vst3Device final : public DeviceInstance,
                         private juce::AudioProcessorListener {
public:
    Vst3Device(std::unique_ptr<juce::AudioPluginInstance> inst, DeviceIdentity id);
    ~Vst3Device() override;

    [[nodiscard]] const DeviceIdentity& identity() const noexcept override { return id_; }
    [[nodiscard]] bool loaded() const noexcept override { return inst_ != nullptr; }

    [[nodiscard]] std::shared_ptr<DeviceEditor> createEditor(EditorMode, std::string& error) override;

    void prepare(double sampleRate, std::int32_t maxFrames) override;
    void setOffline(bool offline) noexcept override { requestedOffline_ = offline; }
    void release() override;
    void process(const engine::NodeIo& io) noexcept override;

    // --- ADR-0207 d2: 64-bit processing -------------------------------------

    /// True when the plug-in says `canProcessSampleSize(kSample64)`, which is
    /// what JUCE's `supportsDoublePrecisionProcessing` asks. Asked once, at
    /// construction: the graph asks before it prepares, and a VST3 does not
    /// change what it supports.
    [[nodiscard]] bool processesDouble() const noexcept override { return canDouble_; }
    [[nodiscard]] bool wantsDeviceTransport() const noexcept override { return true; }
    [[nodiscard]] std::uint64_t processWakeRevision() const noexcept override {
        return pendingEpoch_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool canProcessOnWorker() const noexcept override { return true; }
    /// The graph's width for the next `prepare`. A VST3 fixes its sample
    /// size in `setupProcessing`, at activation, so it is set up at 64 only
    /// when it will be handed double, and at 32 in a graph at 32 whatever it
    /// supports: the width is the graph's (Cubase's switch, ADR-0207 d2).
    void willBeHanded(engine::Precision width) override {
        handed64_ = width == engine::Precision::Float64;
    }
    /// Set up at `kSample64` now. Message thread, or while not processing.
    [[nodiscard]] bool processingDouble() const noexcept { return double_; }
    [[nodiscard]] std::int32_t sidechainInputChannels() const noexcept override { return keyChannels_; }
    std::vector<OutputPort> additionalOutputs() const override;
    void configureOutputs(std::span<const std::uint32_t> ports) override;
    bool configureSidechain(bool active) override {
        if(active && keyChannels_<=0)return false;
        keyRequested_=active;return true;
    }

    // --- the two declarations, mapped straight through ----------------------

    /// VST3's `kInfiniteTail` is `INT64_MAX` and so is `engine::kInfiniteTail`;
    /// they are the same constant on purpose, so this is a mapping and not a
    /// translation. JUCE reports the tail in SECONDS, so the conversion is
    /// here, and the infinite case is a branch rather than an arithmetic
    /// accident -- multiplying an infinity by a sample rate does not give you
    /// INT64_MAX, it gives you undefined behaviour.
    ///
    /// READ ON THE MESSAGE THREAD, AND KEPT. The graph asks every block, on
    /// the audio thread, and JUCE answers by calling the plug-in's
    /// `getTailSamples`, which the SDK marks [UI-thread & Setup Done] -- and
    /// during a reactivation it ran while the message thread had the plug-in
    /// in `setupProcessing`. A VST3 says its tail when it is set up, so it is
    /// read at construction and after each activation, and this returns that.
    [[nodiscard]] std::int64_t tailSamples() const noexcept override {
        return tail_.load(std::memory_order_acquire);
    }

    /// Whatever `getLatencySamples()` says, and nothing added. ADR-0058
    /// decision 4: the device buffer is NOT included here, or every
    /// compensated track is wrong by up to 4096 samples.
    [[nodiscard]] std::int32_t latencySamples() const noexcept override;
    [[nodiscard]] engine::LatencyReport latencyReport() const noexcept override;

    // --- parameters ---------------------------------------------------------

    [[nodiscard]] std::int32_t paramCount() const noexcept override {
        return static_cast<std::int32_t>(params_.size());
    }
    [[nodiscard]] const ParamDescriptor* paramAt(std::int32_t i) const noexcept override;
    [[nodiscard]] ParamValue getParam(const std::string& paramId) const noexcept override;
    [[nodiscard]] std::string paramText(const std::string& paramId,
                                        double normalized) const override;
    [[nodiscard]] ParameterTextValue paramValueFromText(const std::string&, const std::string&) const override;
    bool setParam(const std::string& paramId, const ParamValue& v) override;
    bool supportsParameterPair(const ParameterPair& values) const noexcept override;
    bool setParameterPair(const ParameterPair& values) override;

    // --- state (ADR-0038) ---------------------------------------------------

    [[nodiscard]] std::vector<std::string> stateRoles() const override;
    [[nodiscard]] std::vector<std::uint8_t> saveState(const std::string& role) const override;
    bool loadState(const std::string& role, const std::vector<std::uint8_t>& b) override;
    // SC-329: the plug-in's programs and `.vstpreset` files.
    [[nodiscard]] std::vector<std::string> programNames() const override;
    [[nodiscard]] std::int32_t currentProgram() const override;
    bool selectProgram(std::int32_t index) override;
    [[nodiscard]] bool loadsPresetFiles() const noexcept override { return inst_ != nullptr; }
    [[nodiscard]] std::string presetFilePattern() const override { return "*.vstpreset"; }
    bool loadPresetFile(const std::string& path, std::string& error) override;

    // --- ADR-0066: a latency change is REPORTED and nothing else ------------

    /// Bumped whenever the plugin reports a new latency. The message thread
    /// polls or is woken, coalesces, recomputes the schedule OFF-THREAD and
    /// republishes by atomic pointer swap (ADR-0019's machinery).
    ///
    /// This class must NEVER call back into the graph from the notification.
    /// Recomputing on the thread the report arrives on is the bug ADR-0066
    /// exists to prevent: a Pro-Q 3 switching to linear phase reports several
    /// times in milliseconds, and each report would build a schedule nobody
    /// uses while holding up whatever thread Steinberg chose to call us on.
    [[nodiscard]] std::uint64_t latencyEpoch() const noexcept override {
        return latencyEpoch_.load(std::memory_order_acquire);
    }

    /// Set by the same notification. A change of parameters, programs or
    /// anything else the plugin declares dirty (SPEC 7.3's boundary list).
    /// Not moved by our own `loadState` or `setParam` (ADR-0142).
    /// Exact owner-side channel-shape stamp. Equality preserves prepare's
    /// existing total-channel guard without disturbing an already live node.
    [[nodiscard]] std::uint64_t shapeEpoch() const noexcept override {
        return shapeEpoch_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::uint64_t preparationShapeEpoch() const noexcept override {
        if(!inst_)return 0;
        return busLayoutStamp() ^ (outputRevision_ * 0x9e3779b97f4a7c15ULL) ^
               (wantsKeyBusEnabled()?(std::uint64_t{1}<<63):0);
    }
    [[nodiscard]] std::uint64_t stateEpoch() const noexcept override {
        return stateEpoch_.load(std::memory_order_acquire);
    }
    /// The boundaries our own load or set caused, and which were therefore
    /// not counted in `stateEpoch` -- how a test sees the mute engage.
    [[nodiscard]] std::uint64_t mutedStateSignals() const noexcept {
        return mutedStateSignals_.load(std::memory_order_acquire);
    }

    /// Whether THIS instance can carry per-note expression.
    ///
    /// No longer a constant. It is true when the raw `IAudioProcessor` was
    /// reachable and we are driving `process()` ourselves (ADR-0073), false
    /// when we fell back to JUCE's `processBlock` — whose MidiBuffer path
    /// hardcodes `noteId = -1` and quantises velocity to 7 bits (ADR-0057).
    ///
    /// Reported per instance rather than per build, because the fallback is
    /// a real runtime possibility and a plugin on the slow path must not be
    /// described as if it were on the fast one.
    [[nodiscard]] bool supportsNoteExpression() const noexcept {
        return processor_ != nullptr;
    }

    /// Events for the next block, BLOCK-relative (ADR-0081). A node inside a
    /// graph does not need this — `process` reads `io.events` directly.
    bool pushEvent(const engine::Event& e) noexcept;

    /// Events refused because a queue was full, and because they fell outside
    /// their segment. Kept apart for the reason ADR-0081 gives.
    [[nodiscard]] std::int64_t eventsDropped() const noexcept {
        return events_.dropped() + routed_.dropped();
    }
    /// Parameter changes refused: no free queue, or a full one. MpeMidi's
    /// IMidiMapping path lands here as well as ordinary automation.
    [[nodiscard]] std::int64_t paramsDropped() const noexcept { return paramChanges_.dropped(); }
    [[nodiscard]] std::uint32_t unsupportedControllers() const noexcept {
        return unsupportedControllers_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::int64_t eventsOutOfRange() const noexcept {
        return events_.outOfRange() + routedOutOfRange_;
    }

    // --- ADR-0097: which way per-note expression reaches this plugin -------

    /// Ask for a route. Any thread; the audio thread applies it on the next
    /// physical callback, ending every sounding note on the channel it
    /// began on first. `Auto` resolves against `expressionCaps()`.
    bool setExpressionRoute(engine::RouteChoice c) noexcept override {
        requestedRoute_.store(static_cast<std::uint8_t>(c), std::memory_order_release);
        return true;
    }
    [[nodiscard]] std::optional<engine::MpeOutputZone> mpeOutputZone() const noexcept override;
    bool setMpeOutputZone(engine::MpeOutputZone zone) noexcept override;

    /// The route in use now. Any thread.
    [[nodiscard]] engine::ExpressionRoute expressionRoute() const noexcept {
        return static_cast<engine::ExpressionRoute>(routeInUse_.load(std::memory_order_acquire));
    }

    /// What the plugin declared, probed once in the constructor. Immutable
    /// afterwards, so any thread may read it.
    [[nodiscard]] const engine::ExpressionCaps& expressionCaps() const noexcept { return caps_; }

    /// The router, for its counters. Audio thread, or while not processing.
    [[nodiscard]] const engine::MpeRouter& expressionRouter() const noexcept { return router_; }

    /// How many times `prepare` actually re-activated the plugin. A second
    /// prepare with the same rate, size and channels must not -- see the guard
    /// at the top of `prepare`, which never fired until ADR-0097 found why.
    [[nodiscard]] std::int64_t activations() const noexcept { return activations_; }
    /// A reactivation holds the plug-in now (`ReactivationGate`). Any thread.
    [[nodiscard]] bool reactivating() const noexcept { return gate_.closed(); }

    /// True when the raw interface was reached and the fast path is live.
    [[nodiscard]] bool usingRawProcessor() const noexcept { return processor_ != nullptr; }

    /// ADR-0091: an instrument consumes the note stream. CACHED, because
    /// `getPluginDescription()` builds a `PluginDescription` full of `String`s
    /// and this is read on the audio thread every block.
    [[nodiscard]] bool producesNotes() const noexcept override { return inst_ && inst_->producesMidi(); }
    [[nodiscard]] engine::EventFlow eventFlow() const noexcept override {
        return instrument_ ? engine::EventFlow::Consume : engine::EventFlow::Through;
    }

    /// The raw interface JUCE exposes, and the route to note expression
    /// without reimplementing discovery, state and parameters. Null when the
    /// instance is not actually a VST3 -- which cannot happen while VST3 is
    /// the only format registered, and is checked rather than assumed.
    [[nodiscard]] void* rawComponent() const noexcept;

private:
    bool instrument_ = false;   ///< see eventFlow(); set once in the constructor
    /// True while `setParam` runs. JUCE tells its listeners about the value
    /// we just set, synchronously, on this thread; that is not an edit
    /// (ADR-0124). A plugin that re-broadcasts later is the echo guard's.
    struct HostMutationScope;
    [[nodiscard]] bool hostMutationOnCurrentThread() const noexcept;
    std::atomic<std::uint32_t> hostMutations_{0};
    /// JUCE's parameter index -> ours. `readParameters` skips null entries,
    /// so the two are not the same list.
    std::vector<std::int32_t> juceToOurs_;

    // juce::AudioProcessorListener
    void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails& d) override;
    // ADR-0110: VST3 broadcasts arrive on the plugin's UI thread through
    // JUCE's listener; begin/end are VST3's beginEdit/endEdit.
    void audioProcessorParameterChanged(juce::AudioProcessor*, int index, float value) override;
    void audioProcessorParameterChangeGestureBegin(juce::AudioProcessor*, int index) override;
    void audioProcessorParameterChangeGestureEnd(juce::AudioProcessor*, int index) override;

    void readParameters();

    struct PlayHead final : juce::AudioPlayHead {
        const engine::DeviceTransport* clock = nullptr;
        [[nodiscard]] juce::Optional<PositionInfo> getPosition() const override;
    };

    std::weak_ptr<DeviceEditor> editor_;
    PlayHead playHead_;
    std::unique_ptr<juce::AudioPluginInstance> inst_;
    mutable unsigned stateStreams_ = 0; ///< message thread, JUCE's last complete chunk or loaded image
    DeviceIdentity id_;
    std::vector<ParamDescriptor> params_;
    std::vector<juce::AudioProcessorParameter*> handles_;

    juce::AudioBuffer<float> scratch_;
    /// The same at 64, when the plug-in is set up at `kSample64`.
    juce::AudioBuffer<double> scratch64_;
    juce::AudioBuffer<float> inputScratch_;
    juce::AudioBuffer<double> inputScratch64_;
    struct PreparedBus { std::int32_t channels=0, offset=0; };
    std::vector<PreparedBus> inputLayout_,outputLayout_;
    std::vector<Steinberg::Vst::AudioBusBuffers> inputBuses_,outputBuses_;
    std::int32_t mainInputBus_=0,keyInputBus_=-1,keyChannels_=0,mainOutputChannels_=0;
    bool keyRequested_=false,defaultKeyEnabled_=false;
    std::uint64_t preparedShape_=0;
    std::uint64_t requestedOutputs_ = 0, enabledByHost_ = 0, outputRevision_ = 0;
    [[nodiscard]] bool wantsKeyBusEnabled() const noexcept { return defaultKeyEnabled_ || keyRequested_; }
    void readInputBusRoles(); // constructor / deactivated owner only
    void prepareAudioBuses();
    juce::MidiBuffer midi_;

    /// The raw interface, when we could reach it. Null means JUCE's
    /// processBlock is driving and note expression is unavailable. Holds a
    /// reference of its own (`queryInterface` adds one), released when it is
    /// asked for again and in the destructor.
    Steinberg::Vst::IAudioProcessor* processor_ = nullptr;
    /// `tailSamples`, as the plug-in last said it on the message thread.
    std::atomic<std::int64_t> tail_{engine::kInfiniteTail};
    /// What the plug-in says its tail is now. Message thread, set up.
    [[nodiscard]] std::int64_t readTail() const noexcept;
    Vst3EventList   events_, outputEvents_;

    // ADR-0097. The router's output is sized at prepare and reused.
    engine::ExpressionCaps caps_{};
    std::int32_t programSteps_ = 0;
    engine::MpeRouter router_;
    std::vector<engine::MpeOut> routedStore_;
    engine::MpeOutList routed_;
    std::int64_t routedOutOfRange_ = 0;
    std::atomic<std::uint32_t> unsupportedControllers_{0};
    std::atomic<std::uint8_t> requestedRoute_{0};    ///< engine::RouteChoice
    std::uint8_t appliedRoute_ = 0;                  ///< audio thread only
    std::atomic<std::uint8_t> routeInUse_{0};        ///< engine::ExpressionRoute
    bool acceptsMpeOutput_ = false;                  ///< probed at construction
    std::atomic<std::uint8_t> requestedMpeZone_{engine::MpeOutputZone{}.packed()};
    std::uint64_t expressionConfigBlock_ = 0;        ///< audio thread, and prepare

    Vst3ParamChanges paramChanges_;
    Vst3ParamChanges outParams_;

    /// SC-310, ADR-0073's hand-over, built. ADI calls the processor itself, so JUCE's `processBlock`, which
    /// hands the processor what was set on the controller, never runs: a value the host sets (the panel,
    /// Undo, Delete to default, a project's rows at open) reached the edit controller and stopped there.
    /// Each set is posted here, one slot per parameter, and the next process call sends every slot that
    /// changed at the segment's start through `paramChanges_`. Sized at construction (the parameter list
    /// is read once), written from the message thread, read on the audio thread: no lock, no allocation.
    struct PendingParam {
        std::atomic<double> value{0.0};
        std::atomic<std::uint32_t> sequence{0};
    };
    std::unique_ptr<PendingParam[]> pending_;
    std::vector<std::uint32_t> wireIds_;      ///< the VST3 ParamID of each of `params_`
    std::vector<std::uint8_t> wireValid_;     ///< 1 when that id is numeric (a VST3 ParamID)
    std::vector<std::uint32_t> pendingSent_;  ///< audio thread: the sequence last sent, per slot
    struct Posted { std::size_t index; std::uint32_t sequence; double value; };
    std::vector<Posted> posted_; // audio-thread snapshot, sized once alongside pending_
    std::atomic<std::uint32_t> pairRevision_{0};
    std::atomic<std::uint32_t> pendingEpoch_{0};
    std::uint32_t pendingSeen_ = 0;           ///< audio thread: the epoch last drained in full
    /// Message thread: post parameter `i`'s value for the processor.
    void postToProcessor(std::size_t i, double normalized) noexcept;
    /// Audio thread: every posted value not yet sent, at offset 0 of this call.
    void drainPosted() noexcept;
    /// Message thread (under ReactivationGate::Hold): discard stale posted edits
    /// queued before a full state or preset replacement.
    void discardPendingPosted() noexcept;

    /// SC-311: the other way. An automation value goes to the processor in the block, and the edit
    /// controller (what ADI's panel and the plug-in's own window show) learns it from the host, as VST3
    /// asks: the audio thread records the last value sent per parameter here, and `pumpMainThread` hands
    /// it to the controller on the message thread, muted so it is not taken for an edit.
    std::unique_ptr<PendingParam[]> followed_;
    std::vector<std::uint32_t> followedSeen_;    ///< message thread: the sequence last handed over
    std::atomic<std::uint32_t> followedEpoch_{0};
    std::uint32_t followedHanded_ = 0;           ///< message thread
    // SC-332: the plug-in said its parameters' titles changed (restartComponent(kParamTitlesChanged),
    // from any thread); the next message-thread pump reads the names and units again.
    std::atomic<std::uint32_t> titlesEpoch_{0};
    std::uint32_t titlesRead_ = 0;               ///< message thread
    void readTitles();
    /// Each VST3 ParamID with its index, sorted, for the audio thread's lookup (no allocation).
    std::vector<std::pair<std::uint32_t, std::int32_t>> wireIndex_;
    /// Audio thread: record that the processor was sent `value` for `wireId`.
    void recordFollowed(std::uint32_t wireId, double value) noexcept;
public:
    /// SC-311: hands the controller the automation values the processor was sent.
    void pumpMainThread() override;
private:
    std::vector<engine::Event> injected_;
    std::size_t injectedUsed_ = 0;
    std::vector<float*> rawIn_, rawOut_;
    std::vector<double*> rawIn64_, rawOut64_;
    bool canDouble_ = false;   ///< `canProcessSampleSize(kSample64)`, asked at construction
    bool handed64_ = false;    ///< the next `prepare` is for a graph handing double
    bool double_ = false;      ///< set up at `kSample64`

    /// The segment into `scratch_` or `scratch64_`, whichever the plug-in is
    /// set up at, from the graph's width: copied, or converted once.
    void copyIn(const engine::NodeIo& io, std::int32_t n, std::int32_t ch) noexcept;
    /// And back out, into the graph's width, the rest of the segment silent.
    void copyOut(const engine::NodeIo& io, std::int32_t n, std::int32_t ch) noexcept;
    /// This segment of the output silent, at the graph's width.
    static void silence(const engine::NodeIo& io) noexcept;
    std::int64_t continuousTime_ = 0;

    [[nodiscard]] std::uint64_t busLayoutStamp() const noexcept;
    std::atomic<std::uint64_t> latencyEpoch_{0};
    std::atomic<std::uint64_t> shapeEpoch_{0};
    std::atomic<std::uint32_t> layoutCheckEpoch_{0};
    std::uint32_t layoutChecked_ = 0;
    std::uint64_t preparedBusStamp_ = 0;
    std::atomic<std::uint64_t> stateEpoch_{0};
    std::atomic<std::uint64_t> mutedStateSignals_{0};
    std::int32_t maxFrames_ = 0;
    std::int32_t channels_ = 2;
    double sampleRate_ = 0.0;
    bool prepared_ = false;
    bool requestedOffline_ = false;
    std::int64_t activations_ = 0;
    /// Holds the audio thread off the plug-in while `prepare`, `release`, or
    /// state/preset calls run, which a live rebuild or save can do while the
    /// last graph still renders this device (ADR-0089 d4).
    mutable ReactivationGate gate_;
    friend ReactivationGate* detail::vst3GateForTesting(Vst3Device&) noexcept;
};

}  // namespace adi::device
