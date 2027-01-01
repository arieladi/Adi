// SPDX-License-Identifier: GPL-3.0-or-later
//
// The device contract, and it contains NO JUCE and NO VST3.
//
// That is the whole design, and it is the finding of docs/DEVICE-CONTRACT-PANEL.md
// turned into a type. The panel scored four designs and the one shaped like a
// plugin was, in its own words, "named after the format that conforms to it
// worst": every property it was proudest of — a real-valued automation lane
// surviving a parameter's range changing — is available to CLAP, to a Pure Data
// patch and to a native device, and NOT to VST3, whose API exposes a real value
// only as a display string.
//
// So the format in hand is the one that fits worst, and shaping the contract
// around it would make Pd, CLAP and a remote AudioGridder device each an
// exception (ADR-0052 decision 4, ADR-0053 decision 1). Hence: this file
// describes what a device IS, `vst3_host.*` describes how one particular API
// is made to look like that, and the graph never learns which it has.
//
// It lives under `src/juce/` because devices are that lane's responsibility and
// for no other reason — same as `device_core.hpp`, and for the same payoff: it
// compiles into `adi_core`, so its tests run on all seven ABIs rather than only
// in the one CI job that has JUCE.

#pragma once

#include "adi/engine/graph.hpp"
#include "juce/device_editor.hpp"
#include "adi/engine/mpe_output.hpp"
#include "adi/engine/param_edits.hpp"

#include <array>
#include <atomic>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace adi::gesture::detail { class ProducerFence; class StateProducerFence; }

namespace adi::device {

struct ParameterTextValue {
    bool supported = false;
    std::optional<double> normalized;
};

// For controls whose own unit is a plain number with an optional unit suffix.
std::optional<double> parameterNumber(std::string_view text, std::string_view unit);

// ---------------------------------------------------------------------------
// SC-315: a mono plug-in on ADI's stereo channel
// ---------------------------------------------------------------------------

/// The plug-in output channel heard on graph channel `graphChannel`, or -1 for silence. A plug-in with one
/// main output is heard on both sides, as Live plays it; one with more is heard channel for channel.
[[nodiscard]] constexpr std::int32_t sourceChannelFor(std::int32_t graphChannel, std::int32_t pluginChannels) noexcept {
    if (graphChannel < pluginChannels) return graphChannel;
    return pluginChannels == 1 ? 0 : -1;
}

/// What a plug-in with one main input is fed from a stereo channel. Live folds the two sides into the
/// one; whether as their average or their sum is the reading owed, so it is this named choice.
enum class MonoInputFold { Average, Sum };
inline constexpr MonoInputFold kMonoInputFold = MonoInputFold::Average;

/// Folds `right` into `mono`, which already holds the left side, `n` samples.
template <class Sample>
void foldIntoMono(Sample* mono, const Sample* right, std::int32_t n) noexcept {
    if (mono == nullptr || right == nullptr) return;
    for (std::int32_t i = 0; i < n; ++i)
        mono[i] = kMonoInputFold == MonoInputFold::Average ? (mono[i] + right[i]) * Sample(0.5) : mono[i] + right[i];
}

// ---------------------------------------------------------------------------
// Parameters
// ---------------------------------------------------------------------------

/// How a parameter's value is expressed. The spellings are
/// `automation_lanes.value_domain`'s, because a lane and the parameter it
/// drives disagreeing about the domain is a silent wrong number.
enum class ParamDomain : std::uint8_t { Normalized = 0, Real = 1, Enum = 2 };

const char* toString(ParamDomain) noexcept;

/// One parameter's value, carrying BOTH representations and saying which are
/// real.
///
/// This is the panel's resolution and the schema already had it:
/// `plugin_params.normalized_value` is `NOT NULL` and `real_value` is
/// nullable. The asymmetry is not an oversight, it is the VST3 edge:
///
///   * `normalized` is ALWAYS authoritative. Every format can produce it, it
///     is what gets sent back to the plugin, and it is what survives a
///     round trip.
///   * `real` is the readable one — 4800 Hz, -6 dB, 120 ms — and it is what
///     makes an automation lane still mean something when the plugin is
///     missing (SPEC 6.3.3) or has remapped its range between versions. CLAP,
///     Pd and native devices supply it. VST3 usually cannot, because
///     `getParamStringByValue` hands back "4.80 kHz" and parsing a localised
///     display string back into a number is a guess, not a conversion.
///
/// `hasReal` is therefore a fact about the plugin, not a flag someone forgot
/// to set, and code that treats a missing real value as zero is the bug this
/// struct exists to make impossible to write by accident.
struct ParamValue {
    double normalized = 0.0;
    double real       = 0.0;
    bool   hasReal    = false;

    [[nodiscard]] static ParamValue fromNormalized(double n) noexcept {
        ParamValue v; v.normalized = n; return v;
    }
    [[nodiscard]] static ParamValue withReal(double n, double r) noexcept {
        ParamValue v; v.normalized = n; v.real = r; v.hasReal = true; return v;
    }
};

/// What a device declares about one parameter.
///
/// `id` is TEXT and not an index, matching `plugin_params.param_id`. An index
/// is a binding, not an identity: VST3 hands out a `ParamID` that is stable for
/// one plugin version and a CLAP plugin may reorder, while a Pd patch's
/// parameter set can change while the project is CLOSED because the patch is a
/// text file someone edited. A string that the source owns is the only identity
/// that survives all three.
/// What a control for a parameter looks like (ADR-0181 d3, 27a item 6).
enum class ParamShape {
    Continuous,   ///< a slider or a knob
    Switch,       ///< two steps: on or off ("Auto Gain" is one)
    Menu,         ///< an enumerated set, drawn by the plug-in's own text
};

struct ParamDescriptor {
    std::string   id;
    std::string   name;
    std::string   unit;
    ParamDomain   domain = ParamDomain::Normalized;
    ParamValue    defaultValue;
    /// Only meaningful when `hasRealRange`; the real-unit bounds, so a lane
    /// written in Hz can be re-normalised if the plugin's range moves.
    double        minReal = 0.0;
    double        maxReal = 0.0;
    bool          hasRealRange = false;
    bool          automatable = true;
    std::uint32_t flags = 0;

    /// How a control for this parameter should be DRAWN, not what it means.
    /// ADR-0181 d3's record needs it: a continuous parameter is a slider, a
    /// two-step one is a switch, an enumerated one is a menu.
    ///
    /// Read from what the plug-in declares -- CLAP's `IS_STEPPED`/`IS_ENUM`,
    /// VST3's step count -- and never guessed from the range. A parameter
    /// with three steps and one with a continuous 0..2 range look identical
    /// from min and max alone, and drawing the second as a menu would take
    /// away every value between.
    ParamShape    shape = ParamShape::Continuous;
    /// Steps INCLUDING both ends, when `shape` is not Continuous. 2 is a
    /// switch. 0 when unknown.
    std::int32_t  stepCount = 0;

    /// The plug-in no longer declares this parameter. ADR-0177 d4, extended
    /// to CLAP by ADR-0179.
    ///
    /// **NOTHING IS DELETED.** The row keeps its place, its lanes, its
    /// mappings and its bindings; it is shown as missing and PLAYS NOTHING,
    /// exactly as a missing plug-in's parameters are (SPEC §7.1). A later
    /// rescan that declares the id again picks it up, with its automation
    /// intact -- the case ADR-0177 set as the test: a removed parameter with
    /// ten thousand automation points loses none of them.
    ///
    /// It is a FLAG rather than a removal because the index is load-bearing:
    /// `ParamEdit::paramIndex` and `ParamOps`' mirror are both keyed by it,
    /// so compacting the list would silently repoint every held index at a
    /// different parameter.
    bool          missing = false;
    // Optional native function pages. Empty keeps the existing ordinary panel layout.
    // Page selection is presentation only; enabling a page is this real parameter's
    // common automation/undo gesture, never a private UI bypass flag.
    std::string   groupId{}, groupName{};
    bool          groupEnableControl = false;
    /// Explicit owner-thread configuration opt-in. Permits a common undoable
    /// UI gesture without making this setting eligible for automation. Other
    /// non-automatable parameters remain read-only unless they opt in.
    bool          configurable = false;
    /// Optional native function presentation metadata. A stable band number is
    /// independent of descriptor order; -1 denotes a global control. Sections
    /// let compact views expose one manageable control set without changing IDs.
    std::int32_t  bandIndex = -1;
    std::string   sectionId{}, sectionName{};
    /// Optional exact captions for discrete values, in normalized step order.
    /// Empty entries retain the ordinary numeric fallback. Construct once;
    /// these are presentation data, not another value-to-parameter mapping.
    std::vector<std::string> choiceLabels{};
};

/// Enough to find the plugin again, and to tell the user what is missing when
/// it cannot be found (ADR-0011). Mirrors `plugin_refs`.
struct DeviceIdentity {
    std::string format;   ///< 'vst3' | 'clap' | 'internal' | whatever was recorded
    std::string uid;
    std::string name;
    std::string vendor;
    std::string version;

    /// What a user is shown when the plugin did not load. Never empty: a
    /// placeholder saying nothing is the failure SPEC 7.1 is about.
    [[nodiscard]] std::string describe() const;
};

// ---------------------------------------------------------------------------
// The format boundary
// ---------------------------------------------------------------------------

/// One loaded device, whatever it actually is.
///
/// Every plugin API in this project implements this and nothing above it knows
/// the difference. The set of virtuals is deliberately small: anything a
/// particular format cannot do is answered conservatively here rather than
/// leaking a capability query upward.
/// Owner-allocated immutable callback identity. The callback borrows one raw
/// binding while its DeviceInstance announcement is held. Owners are reclaimed
/// only by the message thread after a zero-announcement observation.
struct DeviceCaptureBinding {
    std::int64_t deviceId = 0;
    std::shared_ptr<engine::ParamEditCapture> parameters;
    std::shared_ptr<gesture::detail::ProducerFence> parameterFence;
    std::shared_ptr<gesture::detail::StateProducerFence> stateFence;
};

class DeviceInstance {
public:
    virtual ~DeviceInstance() = default;
    DeviceInstance(const DeviceInstance&) = delete;
    DeviceInstance& operator=(const DeviceInstance&) = delete;

    [[nodiscard]] virtual const DeviceIdentity& identity() const noexcept = 0;

    /// False for a device that could not be instantiated. Such a device is
    /// STILL a device and still in the chain — ADR-0011 — it simply passes
    /// audio through and holds its bytes.
    [[nodiscard]] virtual bool loaded() const noexcept = 0;

    /// A nonfatal processing/configuration issue for presentation on Main only.
    /// Empty during ordinary pending work. Read already-published status without
    /// SDK calls or side effects; the view stays valid until the next Main-side
    /// mutation or destruction. Consumers copy it into their publication. This
    /// does not change loaded(), parameter availability or audio behavior.
    [[nodiscard]] virtual std::string_view processingIssue() const noexcept { return {}; }

    // Names commented out, matching `engine::Node::prepare`: MSVC /W4 raises
    // C4100 on an unreferenced parameter in a defaulted body, and the
    // -Werror build turns that into a hard failure that the default local
    // build never shows.
    virtual void prepare(double /*sampleRate*/, std::int32_t /*maxFrames*/) {}
    virtual void release() {}
    /// Owner side. The requested mode is applied on the next prepare.
    virtual void setOffline(bool) noexcept {}

    /// Explicit mode: CLAP's native floating window follows ADR-0076; Hosted
    /// supplies content for ADR-0180's FloatingHost, never for the device strip.
    [[nodiscard]] virtual std::shared_ptr<DeviceEditor> createEditor(EditorMode, std::string& error) {
        error = "This device has no plug-in editor";
        return {};
    }

    // The wrapper can still exist after its device closes. Only the owner
    // retains a lease, while the callback reads the stable atomic counter.
    class EditorAwakeLease {
    public:
        EditorAwakeLease(EditorAwakeLease&&) noexcept = default;
        ~EditorAwakeLease() {
            if (count_) count_->fetch_sub(1, std::memory_order_release);
        }
    private:
        friend class DeviceInstance;
        explicit EditorAwakeLease(const std::shared_ptr<std::atomic<unsigned>>& count) noexcept : count_(count) {
            count_->fetch_add(1, std::memory_order_release);
        }
        std::shared_ptr<std::atomic<unsigned>> count_;
    };
    [[nodiscard]] EditorAwakeLease keepAwakeForHostedEditor() noexcept { return EditorAwakeLease(editorWakeCount_); }
    [[nodiscard]] bool hasHostedEditor() const noexcept {
        return editorWakeCount_->load(std::memory_order_acquire) != 0;
    }


    /// Audio thread. Same contract as `engine::Node::process`.
    virtual void process(const engine::NodeIo& io) noexcept = 0;
    [[nodiscard]] virtual bool wantsDeviceTransport() const noexcept { return false; }
    [[nodiscard]] virtual std::uint64_t processWakeRevision() const noexcept { return 0; }
    [[nodiscard]] std::uint64_t processingRevision() const noexcept {
        return processingRevision_.load(std::memory_order_acquire);
    }
    [[nodiscard]] virtual bool needsBypassTransition(std::int32_t /*configuredLatency*/) noexcept { return false; }
    virtual void processBypassTransition(const engine::NodeIo&) noexcept {}
    /// Actual graph suspension transition, on the same serialized audio owner.
    virtual void didSuspend() noexcept {}
    [[nodiscard]] virtual bool canProcessOnWorker() const noexcept { return false; }

    /// `engine::Node::processesDouble`, for a device (ADR-0207 d2). False by
    /// default: the device is handed float in every graph, converted either
    /// side in a graph at 64, which is Cubase's rule for a plug-in that cannot
    /// take 64-bit. A CLAP whose every port says `SUPPORTS_64BITS` answers
    /// true, and a VST3 that says `canProcessSampleSize(kSample64)`; the Pd
    /// tier in double comes with its own PR. Known at construction, because
    /// the graph asks before it prepares. A device may revise it in a
    /// `prepare` (a CLAP reads its ports only while deactivated, and a rescan
    /// can move them) and is handed the width the graph kept until the graph
    /// is next built, so it takes both; one that does moves `shapeEpoch`,
    /// which asks for that build.
    [[nodiscard]] virtual bool processesDouble() const noexcept { return false; }

    /// `engine::Node::willBeHanded`, for a device: the width the next
    /// `prepare` is for. Message thread, just before `prepare`. A VST3 needs
    /// it, because it is set up at one sample size when it is activated.
    virtual void willBeHanded(engine::Precision /*width*/) {}

    // --- what the scheduler asks (ADR-0043, ADR-0058) ----------------------

    /// Conservative by default: never suspended. A plugin reporting no tail
    /// and then producing one is common enough that `devices.always_process`
    /// exists for it.
    [[nodiscard]] virtual std::int64_t tailSamples() const noexcept {
        return engine::kInfiniteTail;
    }
    /// 0 by default, the OPPOSITE default from the tail. See
    /// `engine::Node::latencySamples`.
    [[nodiscard]] virtual std::int32_t latencySamples() const noexcept { return 0; }
    [[nodiscard]] virtual engine::LatencyReport latencyReport() const noexcept;
    // Cached declaration, owner thread. Zero means no supported key input.
    // Level 1 routes one straight channel prefix into the first auxiliary bus.
    [[nodiscard]] virtual std::int32_t sidechainInputChannels() const noexcept { return 0; }
    // Owner records activation intent before the graph is prepared. Formats
    // needing a bus reactivation do it under their existing preparation gate.
    // Owner-only. The index is a VST3 output bus index or a stable CLAP port ID.
    struct OutputPort { std::uint32_t index; std::string name; };
    [[nodiscard]] virtual std::vector<OutputPort> additionalOutputs() const { return {}; }
    virtual void configureOutputs(std::span<const std::uint32_t>) {}
    virtual bool configureSidechain(bool active) { return !active || sidechainInputChannels()>0; }

    [[nodiscard]] virtual bool producesNotes() const noexcept { return false; }
    /// Whether this device turns notes into audio, and so stops the note
    /// stream (ADR-0091). Through by default, the harmless failure: see
    /// `engine::Node::eventFlow`, including its rule that this is read on the
    /// audio thread and must return a value decided at construction.
    [[nodiscard]] virtual engine::EventFlow eventFlow() const noexcept {
        return engine::EventFlow::Through;
    }

    /// A counter that increases every time this device reports that its
    /// latency moved. ADR-0082's coalescer polls it; ADR-0066 says the
    /// report must do nothing else.
    ///
    /// ON THE CONTRACT rather than on the format types, and that is the
    /// point. `DeviceHost` registered its sources with a `dynamic_cast` to
    /// `Vst3Device` in its first version, which is a format-agnostic host
    /// asking what format it has — ADR-0052 decision 4's exact failure. The
    /// compiler caught it, because the cast needs a JUCE header in a file
    /// that has none.
    ///
    /// **0 means "this device does not report here."** A CLAP device returns
    /// 0 and reports through `ClapHostGlue` instead, because
    /// `clap_host_latency.changed` is a HOST callback — the notification
    /// belongs to the host object, not to the plugin (ADR-0084).
    [[nodiscard]] virtual std::uint64_t latencyEpoch() const noexcept { return 0; }

    /// A counter that increases every time this device reports that its
    /// SHAPE moved — ports, channel counts. ADR-0179.
    ///
    /// Same shape and same reason as `latencyEpoch`: every device answers,
    /// 0 where the concept does not apply, and `DeviceHost` registers a
    /// source for every device unconditionally. The alternative is asking a
    /// device what format it is, which is ADR-0052 decision 4's exact
    /// failure — and which the compiler already caught once, because the
    /// `dynamic_cast` needs a JUCE header in a file that has none.
    ///
    /// **This is what makes ADR-0090 d5's prepare guard legal.** That guard
    /// re-read the port layout on every prepare to notice a rescan, which
    /// `audio-ports.h` forbids while the plugin is active AND which cannot
    /// see a change anyway, because the layout may not move while active
    /// (ADR-0123 item 6). A per-device epoch is the signal that guard should
    /// always have used.
    [[nodiscard]] virtual std::uint64_t shapeEpoch() const noexcept { return 0; }
    /// Owner-side equality stamp for reusing an already prepared instance.
    /// Backends may expose an exact shape fingerprint without changing their
    /// public monotonic notification counter.
    [[nodiscard]] virtual std::uint64_t preparationShapeEpoch() const noexcept { return shapeEpoch(); }

    /// A counter that increases every time this device asks to be restarted
    /// without saying why. ADR-0179.
    ///
    /// Separate from the two above because the CAUSE is what decides the
    /// response (ADR-0084): a latency change is a tap move, a shape change is
    /// a different graph, and a restart nobody explained is treated as the
    /// second, because the conservative answer is the one that cannot corrupt.
    [[nodiscard]] virtual std::uint64_t restartEpoch() const noexcept { return 0; }

    /// MESSAGE THREAD, from the same timer that polls the coalescer. Run
    /// whatever this device has deferred to the main thread. ADR-0179.
    ///
    /// A CLAP plugin defers work with `host.request_callback()` and expects
    /// `on_main_thread` in return; it also asks for a parameter flush with
    /// `params.request_flush()`, which `params.h` says the host answers on
    /// the main thread while the plugin is not processing. Neither is
    /// something the plugin can do for itself, and NOTHING REPORTS a host
    /// that never calls them -- the plugin simply does less than it was
    /// written to do.
    ///
    /// On the contract rather than on a list of glues for the same reason
    /// the three epochs are: `DeviceHost` drives every device it owns and
    /// never asks what format one is (ADR-0052 d4). A device with nothing
    /// deferred does nothing here.
    virtual void pumpMainThread() {}

    // --- ADR-0196: which parameters a lane is driving ----------------------

    /// MESSAGE THREAD. Mark a parameter as driven by automation, or not.
    ///
    /// This is what `broadcastParam` needs and could not have: the producer
    /// side runs on the CLAP audio thread and the VST3 message thread, and
    /// knows only a parameter INDEX, while the knowledge of what is automated
    /// lives on the message thread as `DeviceAutomationBinding::laneFor`,
    /// keyed by `(deviceId, param_ref)`. This carries it across.
    void setParamAutomated(std::int32_t index, bool on) noexcept;
    virtual void setAutomationIndication(std::int32_t index, bool on) noexcept {
        setParamAutomated(index, on);
    }
    [[nodiscard]] bool paramIsAutomated(std::int32_t index) const noexcept;
    /// Forget every mark. Live rebinds update only changed bits.
    void clearAutomatedParams() noexcept;

    /// Echoes dropped because the parameter is being driven by a lane.
    /// Non-zero is normal and healthy; it is the count of ops that would
    /// otherwise have overridden their own automation.
    [[nodiscard]] std::uint64_t echoesFiltered() const noexcept {
        return echoesFiltered_.load(std::memory_order_relaxed);
    }

    /// ADR-0142 (ADR-0110 d1): a CAPTURE BOUNDARY. Moves when the plugin says
    /// its state changed in a way its parameter broadcasts do not carry -- a
    /// preset picked in its browser, a sample dropped on it: VST3's
    /// `restartComponent` and `setDirty`, CLAP's `params.rescan` and
    /// `state.mark_dirty`. The parameter-op glue compares it at every drain
    /// and, when it moved, snapshots the chunk as a `device.loadState` op.
    /// Our own `setParam` and `loadState` do not move it.
    ///
    /// 0, never moving, is "this device never signals". A CLAP device
    /// reports its HOST's count, shared by every plugin that host serves
    /// until each has a `clap_host_t` of its own (ADR-0123 C4); the glue's
    /// hash comparison is what tells which plugin actually changed.
    [[nodiscard]] virtual std::uint64_t stateEpoch() const noexcept { return 0; }

    /// ADR-0146, ADR-0149: play per-note expression on this route. Message
    /// thread; the format applies it where it is safe. False: this device
    /// cannot take a chosen route, and the session reports that, keeping the project's row.
    virtual bool setExpressionRoute(engine::RouteChoice) { return false; }

    /// Message thread. The requested zone is used only when the active dialect is MIDI-MPE.
    /// nullopt means this instance has no MIDI-MPE output configuration.
    [[nodiscard]] virtual std::optional<engine::MpeOutputZone> mpeOutputZone() const noexcept { return std::nullopt; }
    virtual bool setMpeOutputZone(engine::MpeOutputZone) noexcept { return false; }

    // --- parameters --------------------------------------------------------

    [[nodiscard]] virtual std::int32_t paramCount() const noexcept { return 0; }
    [[nodiscard]] virtual const ParamDescriptor* paramAt(std::int32_t) const noexcept {
        return nullptr;
    }
    /// By `param_id`, not index. Returns nullptr when the device does not have
    /// it — which is the ordinary case for a project saved against a newer
    /// version of the plugin, not an error.
    [[nodiscard]] virtual const ParamDescriptor* findParam(
        const std::string& paramId) const noexcept;

    [[nodiscard]] virtual ParamValue getParam(const std::string& paramId) const noexcept;

    /// The PLUG-IN'S OWN TEXT for a value, units and all -- CLAP's
    /// `value_to_text`, VST3's `getParamStringByValue`. Empty when the
    /// plug-in offers none, and then the caller formats the number itself.
    ///
    /// ADR-0181 d3 puts this in the parameter feed on purpose: a host that
    /// formats "4800.0" where the plug-in would say "4.80 kHz" is showing a
    /// number the user cannot match to the plug-in's own window. VST3 has
    /// only ever been able to give a string, which is why the contract asks
    /// for one rather than for a unit and a scale.
    [[nodiscard]] virtual std::string paramText(const std::string& paramId,
                                                double normalized) const {
        (void) paramId; (void) normalized;
        return {};
    }
    /// Message thread. A supported parser with no value refused the text.
    [[nodiscard]] virtual ParameterTextValue paramValueFromText(const std::string&, const std::string&) const {
        return {};
    }

    /// Message thread. The op log is the source of truth (ADR-0038); this
    /// pushes a value the log has already recorded into the live plugin.
    virtual bool setParam(const std::string& paramId, const ParamValue& v);

    /// Message/owner thread. True for live listening-only switches (ADR-0272 d7)
    /// that are never saved in project state, never recorded in Undo, and
    /// always suppressed in offline renders.
    [[nodiscard]] virtual bool listeningOnlyParam(const std::string& /*paramId*/) const noexcept {
        return false;
    }

    using ParameterPair = std::array<std::pair<std::string, double>, 2>;
    /// Owner thread, normalized values. A supported pair is accepted together
    /// or refused with neither value changed. Single-parameter devices keep
    /// their existing editing path.
    [[nodiscard]] virtual bool supportsParameterPair(const ParameterPair&) const noexcept { return false; }
    virtual bool setParameterPair(const ParameterPair&) { return false; }
    /// Message thread: an accepted control is still waiting for processing.
    /// State recall must supersede it even if the serialized chunk is equal.
    [[nodiscard]] virtual bool hasPendingParamChanges() const noexcept { return false; }

    // --- opaque state (ADR-0038) -------------------------------------------

    /// The stream roles this device produces: 'component', 'controller', ...
    /// Empty for a device with no opaque state.
    [[nodiscard]] virtual std::vector<std::string> stateRoles() const { return {}; }
    [[nodiscard]] virtual std::vector<std::uint8_t> saveState(const std::string&) const {
        return {};
    }
    /// Owner-side diagnostic after an unavailable state capture. A device
    /// that reports this may keep the last persisted state when saving.
    [[nodiscard]] virtual std::string_view stateCaptureIssue() const noexcept { return {}; }
    virtual bool loadState(const std::string&, const std::vector<std::uint8_t>&) {
        return false;
    }

    // --- the plug-in's own presets (SC-329) ----------------------------------
    // Chosen from the device's menu. Both change the plug-in's state as the user's own act, a
    // capture boundary (`stateEpoch` moves), so the parameter glue records it as one undo step.

    /// Its program list, where it declares one (a VST3's programs). Empty: it declares none.
    [[nodiscard]] virtual std::vector<std::string> programNames() const { return {}; }
    [[nodiscard]] virtual std::int32_t currentProgram() const { return -1; }
    /// Message thread.
    virtual bool selectProgram(std::int32_t) { return false; }
    /// Whether it loads a preset file of its own format (a VST3's `.vstpreset`; a CLAP's own file,
    /// through its preset-load extension), and the chooser's pattern for one.
    [[nodiscard]] virtual bool loadsPresetFiles() const noexcept { return false; }
    [[nodiscard]] virtual std::string presetFilePattern() const { return "*"; }
    /// Message thread; `path` is UTF-8.
    virtual bool loadPresetFile(const std::string& path, std::string& error) {
        (void) path;
        error = "This plug-in does not load preset files.";
        return false;
    }

    /// Where this device's own parameter broadcasts go (ADR-0110, ADR-0124).
    /// Set by the glue on the message thread; read by whichever thread the
    /// format broadcasts on. The capture behind it is single-producer, which
    /// is why it is per device. Null unhooks; the capture must outlive the
    /// unhooking, because a push may be in flight.
    void setParamSink(engine::ParamEditCapture* capture, std::int64_t deviceId) noexcept;
    [[nodiscard]] bool hasParamSink() const noexcept {
        return captureBinding_.load(std::memory_order_acquire) != nullptr || sink_.load(std::memory_order_acquire) != nullptr;
    }
    /// Session-bound capture owns the complete binding. Allocation occurs before
    /// publication; detach itself never allocates. A zero reader observation is
    /// required before retired callback owners may be destroyed.
    void installCaptureBinding(std::shared_ptr<const DeviceCaptureBinding>);
    void detachCaptureBinding() noexcept;
    bool collectCaptureBindings() noexcept;
    void reportCaptureFault() noexcept;
    [[nodiscard]] bool captureCallbacksQuiescent() const noexcept;
    class StateSignal {
    public:
        ~StateSignal();
        StateSignal(const StateSignal&) = delete;
        StateSignal& operator=(const StateSignal&) = delete;
    private:
        explicit StateSignal(DeviceInstance&) noexcept;
        DeviceInstance* owner_ = nullptr;
        const DeviceCaptureBinding* binding_ = nullptr;
        bool reserved_ = false;
        friend class DeviceInstance;
    };
    /// SDK adapter holds this stack token across its unmuted state epoch
    /// publication. It performs no allocation or shared-owner transition.
    [[nodiscard]] StateSignal beginStateSignal() noexcept { return StateSignal(*this); }

protected:
    DeviceInstance() = default;
    // A real SDK reset or state load invalidates the previous silence proof.
    void invalidateMeasuredSilence() noexcept { processingRevision_.fetch_add(1, std::memory_order_release); }

    /// A format's broadcast, on the format's thread: pushed into the sink if
    /// one is set, dropped otherwise. `normalized` is the wire unit; a
    /// gesture begin or end carries no value.
    /// A FIXED bitmask, never resized, because the audio thread reads it.
    /// 1024 parameters is past anything measured here (Pro-Q 3 is the widest
    /// at a few hundred) and a vector that could reallocate under a reader is
    /// not a trade worth making for the tail. An index past the end is simply
    /// not automated, which is the safe answer: the echo is let through and
    /// becomes an op, which is wrong but visible, rather than swallowed.
    static constexpr std::size_t kAutomatedWords = 16;   ///< 16 x 64 = 1024
    std::array<std::atomic<std::uint64_t>, kAutomatedWords> automated_{};
    std::atomic<std::uint64_t> echoesFiltered_{0};

    /// False only for an automation echo. Forward real gestures to the
    /// processor even when no edit capture sink is installed.
    bool broadcastParam(std::int32_t index, engine::ParamEventKind kind,
                        double normalized) noexcept;

private:
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    const std::shared_ptr<std::atomic<unsigned>> editorWakeCount_ = std::make_shared<std::atomic<unsigned>>(0u);
    std::atomic<std::uint64_t> processingRevision_{1};
    std::atomic<engine::ParamEditCapture*> sink_{nullptr};
    std::atomic<std::int64_t> sinkDevice_{0};
    const DeviceCaptureBinding* acquireCaptureBinding(bool& admitted) noexcept;
    void releaseCaptureBinding() noexcept;
    std::atomic<const DeviceCaptureBinding*> captureBinding_{nullptr};
    std::atomic<std::uint64_t> captureReaders_{0};
    std::vector<std::shared_ptr<const DeviceCaptureBinding>> captureOwners_;
    std::array<std::atomic<std::uint64_t>, kAutomatedWords> gesturing_{};
};

// ---------------------------------------------------------------------------
// The missing plugin (ADR-0011, SPEC 7.1)
// ---------------------------------------------------------------------------

/// A device that could not be instantiated, and is therefore STILL A DEVICE.
///
/// The rule it implements has three parts and all three are easy to get wrong
/// in a way nobody notices until a session is opened on another machine:
///
///   1. **It is never dropped.** Dropping it silently rewires the signal path —
///      a chain of four with the second missing becomes a chain of three, and
///      everything downstream now receives something it has never received.
///   2. **Its state survives byte for byte.** The bytes are opaque to us, so
///      "preserve" means exactly that: hand back what was handed in, on a
///      machine that has the plugin. Re-encoding, truncating or normalising
///      them is the same as losing them.
///   3. **The identity is surfaced.** "A plugin is missing" is not actionable;
///      "Valhalla VintageVerb 2.1.0 by Valhalla DSP" is.
///
/// It passes audio through unchanged rather than silencing, because a bypassed
/// insert is what the user would have chosen and silence is not recoverable by
/// listening.
class MissingDevice final : public DeviceInstance {
public:
    explicit MissingDevice(DeviceIdentity id) : id_(std::move(id)) {}

    [[nodiscard]] const DeviceIdentity& identity() const noexcept override { return id_; }
    [[nodiscard]] bool loaded() const noexcept override { return false; }

    void process(const engine::NodeIo& io) noexcept override;
    /// A pass-through is exact at either width.
    [[nodiscard]] bool processesDouble() const noexcept override { return true; }

    /// A pass-through adds no delay and holds nothing back. Declaring a tail
    /// here would keep a whole chain awake for a device that is doing nothing.
    [[nodiscard]] std::int64_t tailSamples() const noexcept override { return 0; }
    [[nodiscard]] std::int32_t latencySamples() const noexcept override { return 0; }

    /// The recorded parameter values, read back from `plugin_params`. They are
    /// why SPEC 6.3.3 prefers a 'real' automation domain: with the plugin
    /// absent, `normalized` 0.42 means nothing and "4800 Hz" still does.
    void addParam(ParamDescriptor d, ParamValue v);

    [[nodiscard]] std::int32_t paramCount() const noexcept override {
        return static_cast<std::int32_t>(params_.size());
    }
    [[nodiscard]] const ParamDescriptor* paramAt(std::int32_t i) const noexcept override;
    [[nodiscard]] ParamValue getParam(const std::string& paramId) const noexcept override;
    bool setParam(const std::string& paramId, const ParamValue& v) override;

    /// Held, not interpreted. This is rule 2 above.
    void keepState(const std::string& role, std::vector<std::uint8_t> bytes);
    [[nodiscard]] std::vector<std::string> stateRoles() const override;
    [[nodiscard]] std::vector<std::uint8_t> saveState(const std::string& role) const override;
    bool loadState(const std::string& role, const std::vector<std::uint8_t>& b) override;

private:
    DeviceIdentity id_;
    std::vector<ParamDescriptor> params_;
    std::vector<ParamValue> values_;
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> state_;
};

// ---------------------------------------------------------------------------
// The node the graph actually sees
// ---------------------------------------------------------------------------

/// Wraps ONE `DeviceInstance` as an `engine::Node`.
///
/// This type is the reason there is no `Vst3Device` with a chain behind it.
/// Hybrid tracks, modulation, suspension and delay compensation are implemented
/// once, against `Node`, and a plugin reaches them by being one — rather than
/// each of those growing a second implementation that diverges on the third bug
/// (ADR-0052 decision 4).
///
/// It forwards the three declarations rather than answering them itself,
/// EXCEPT where the project overrides:
///
///   * `always_process` (`devices.always_process`) forces `kInfiniteTail`,
///     which is ADR-0043's escape hatch for a plugin that reports no tail and
///     then produces one.
///   * a bypassed device runs no DSP; the graph supplies delayed dry audio
///     and retains its latency (ADR-0203 d4).
class DeviceNode final : public engine::Node {
public:
    explicit DeviceNode(DeviceInstance& inst);

    void prepare(double sampleRate, std::int32_t maxFrames) override;
    void release() override;
    void process(const engine::NodeIo& io) noexcept override;
    [[nodiscard]] bool wantsDeviceTransport() const noexcept override {
        return inst_ && inst_->wantsDeviceTransport();
    }
    [[nodiscard]] bool canProcessOnWorker() const noexcept override {
        return inst_ && inst_->canProcessOnWorker();
    }
    [[nodiscard]] const void* workerAffinity() const noexcept override { return inst_; }

    [[nodiscard]] bool hasBypass() const noexcept override { return true; }
    void processActive(const engine::NodeIo& io) noexcept override;
    [[nodiscard]] bool needsBypassTransition(std::int32_t configuredLatency) noexcept override;
    void processBypassTransition(const engine::NodeIo& io) noexcept override;
    void didSuspend() noexcept override;

    [[nodiscard]] std::int64_t tailSamples() const noexcept override;
    [[nodiscard]] std::int32_t latencySamples() const noexcept override;
    [[nodiscard]] engine::LatencyReport latencyReport() const noexcept override;
    [[nodiscard]] bool alwaysProcess() const noexcept override { return always_.load(std::memory_order_relaxed); }
    [[nodiscard]] bool needsMeasuredTail() const noexcept override { return hosted_; }
    [[nodiscard]] bool suspensionInhibited() const noexcept override;
    [[nodiscard]] std::uint64_t processWakeRevision() const noexcept override {
        return inst_ ? inst_->processWakeRevision() + inst_->processingRevision() : 0;
    }
    [[nodiscard]] std::uint64_t processingRevision() const noexcept override { return inst_ ? inst_->processingRevision() : 0; }
    [[nodiscard]] engine::EventFlow eventFlow() const noexcept override;
    [[nodiscard]] engine::EventFlow eventFlowAfterBypass(bool bypass) const noexcept override;
    [[nodiscard]] std::int64_t tailSamplesAfterBypass(bool bypass) const noexcept override;
    void didSuspendAfterBypass(bool bypass) noexcept override;
    /// The instance's answer. Bypass passes through at whichever width the
    /// node is handed, so it does not change the answer.
    [[nodiscard]] bool processesDouble() const noexcept override {
        return inst_ != nullptr && inst_->processesDouble();
    }
    [[nodiscard]] std::uint64_t preparationShapeEpoch() const noexcept override {
        return inst_ != nullptr ? inst_->preparationShapeEpoch() : 0;
    }
    void willBeHanded(engine::Precision width) override {
        handed_ = width;
        if (inst_ != nullptr) inst_->willBeHanded(width);
    }
    /// The width the graph that prepared this node last said it would hand
    /// it, whatever the instance says now. Message thread.
    [[nodiscard]] engine::Precision handed() const noexcept { return handed_; }
    [[nodiscard]] const char* name() const noexcept override { return "device"; }

    /// `devices.always_process`. Message thread.
    void setAlwaysProcess(bool v) noexcept { always_.store(v, std::memory_order_relaxed); }
    void setInstrumentAwake(bool v) noexcept { instrumentAwake_.store(v, std::memory_order_relaxed); }
    void setOfflineRender(bool v) noexcept { offlineRender_.store(v, std::memory_order_relaxed); }

    /// `devices.enabled` = 0. A bypassed device stays in the graph so the
    /// topology — and therefore every other node's compensation — does not
    /// change when someone clicks bypass.
    void setBypassed(bool v) noexcept { bypassed_.store(v, std::memory_order_relaxed); }
    [[nodiscard]] bool bypassed() const noexcept override { return bypassed_.load(std::memory_order_relaxed); }
    void setSidechainListen(bool v) noexcept { sidechainListen_.store(v, std::memory_order_relaxed); }
    [[nodiscard]] bool sidechainListen() const noexcept { return sidechainListen_.load(std::memory_order_relaxed); }

    [[nodiscard]] DeviceInstance& instance() const noexcept { return *inst_; }

private:
    DeviceInstance* inst_ = nullptr;
    const bool hosted_;
    engine::Precision handed_ = engine::Precision::Float32;
    std::atomic<bool> instrumentAwake_{false};
    std::atomic<bool> offlineRender_{false};
    std::atomic<bool> always_{false};
    std::atomic<bool> bypassed_{false};
    std::atomic<bool> sidechainListen_{false};
};

/// A device that must be DEACTIVATED to take a new layout, rate or sample
/// size, held off the audio thread while it is. ADR-0089 d4 has a rebuild
/// prepare the next graph while the last one still renders, and both hold
/// the same devices: a `prepare` that stops, deactivates and reallocates a
/// plug-in would do it under a `process` call the audio thread is still
/// making, on buffers being freed (a use-after-free, measured under ASan).
///
///   audio thread:    `const ReactivationGate::Pass pass(gate);`
///                    `if (!pass) { passThrough(io); return; }`
///   message thread:  `const ReactivationGate::Hold hold(gate);` around the
///                    span from the first stop to the last allocation.
///
/// `Hold` closes the gate and then waits for every call already inside to
/// leave -- one `process` call at most, and nothing at all when no audio
/// runs -- so the message thread owns the plug-in until it opens it again.
/// A call that starts meanwhile passes its audio through. Both sides are
/// sequentially consistent: either the call sees the gate closed, or the
/// wait sees the call inside; neither can miss the other. A `prepare` that
/// changes nothing never takes it, so a rebuild costs a device no block.
///
/// Every audio-thread call into the plug-in passes it, not `process` alone:
/// the graph also asks each node for its tail every block. A `Pass` never
/// waits, so one made on the message thread inside a `Hold` -- a plug-in's
/// callback during `activate` -- is turned away rather than deadlocked.
class ReactivationGate {
public:
    class Pass {
    public:
        explicit Pass(ReactivationGate& g) noexcept : g_(g) {
            g_.inside_.fetch_add(1, std::memory_order_seq_cst);
            open_ = !g_.closed_.load(std::memory_order_seq_cst);
        }
        ~Pass() { g_.inside_.fetch_sub(1, std::memory_order_release); }
        Pass(const Pass&) = delete;
        Pass& operator=(const Pass&) = delete;
        [[nodiscard]] explicit operator bool() const noexcept { return open_; }
    private:
        ReactivationGate& g_;
        bool open_ = false;
    };
    class Hold {
    public:
        explicit Hold(ReactivationGate& g) noexcept : g_(g) {
            g_.closed_.store(true, std::memory_order_seq_cst);
            while (g_.inside_.load(std::memory_order_seq_cst) != 0) std::this_thread::yield();
        }
        ~Hold() { g_.closed_.store(false, std::memory_order_seq_cst); }
        Hold(const Hold&) = delete;
        Hold& operator=(const Hold&) = delete;
    private:
        ReactivationGate& g_;
    };
    /// Whether a reactivation holds the gate now. For tests and diagnostics.
    [[nodiscard]] bool closed() const noexcept { return closed_.load(std::memory_order_acquire); }
private:
    std::atomic<bool> closed_{false};
    std::atomic<std::int32_t> inside_{0};
};

/// Copy `io.in` to `io.out` for one segment, or zero the output when there is
/// no input. Shared by `MissingDevice` and by a bypassed `DeviceNode` — the two
/// places where "do nothing" has to mean something specific. At either width:
/// `in64`/`out64` when the call is wide (ADR-0207 d2).
void passThrough(const engine::NodeIo& io) noexcept;

}  // namespace adi::device
