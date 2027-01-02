// SPDX-License-Identifier: GPL-3.0-or-later
//
// A test VST3 instrument whose EDIT CONTROLLER IS REACHABLE -- ADR-0100.
//
// Every MPE synth on the development machine hides its controller (JUCE builds
// the controller as a separate class and never gives a host the object), so the
// half of ADR-0097 that reads a controller -- `probeExpressionCaps`, `Auto`'s
// decisions, and MpeMidi's IMidiMapping PARAMETER path -- had never run against
// anything. This plugin is one class that is both component and controller,
// which is the one arrangement our host can see into, in three variants:
//
//   MPE       IMidiMapping: pitch bend, channel pressure and CC74 on EVERY
//             channel, each to a parameter of its own, plus CC101/100/6 on
//             channel 0 for the Configuration Message. No note expression.
//             It IGNORES kLegacyMIDICCOutEvent, so only the parameter path can
//             move it. Member-channel bend is +/-48 once an MCM has arrived,
//             +/-2 before -- a receiver that was never configured.
//   NoteExpr  INoteExpressionController lists Tuning and two CUSTOM types, and
//             the physical-UI mapping names them for Y and pressure. A host
//             using the defaults (Brightness, Expression) would move nothing.
//   Plain     IMidiMapping maps pitch bend on channel 0 only: a global bend,
//             which is not an MPE receiver. Poly aftertouch drives pressure.
//
// ADR-0142: every variant also has a CHUNK -- a patch number and Drive -- and
// two hidden switches for the state tests. Preset Trigger is the plugin's own
// preset browser: a new patch, Drive moved with no gesture, then
// restartComponent(kParamValuesChanged). Deferred Restart is the same notice
// with nothing changed, as a plugin answering from its own timer sends it.
// The patch is readable as a hidden, read-only parameter only so a test can
// see it; it stands for what a real plugin keeps outside its parameter list.
// Loading a chunk answers with restartComponent too, as real plugins do.
//
// ADR-0089 d4: a hidden one-shot Slow Block switch keeps the process call it
// arrives in inside the plugin for 300 ms, so a test can reactivate the
// device under it. A block longer than setupProcessing's maxSamplesPerBlock
// is refused, as the SDK allows, and writes nothing: a host that resized its
// buffers without setting the plugin up again is heard as silence. Exported
// beside the factory, for tests: `adiFixtureLiveSynths`, how many plugin
// objects are alive, so a reference the host never released shows;
// `adiFixtureInProcess`, how many process calls are inside a plugin now; and
// `adiFixtureOverlaps`, how many setActive or setupProcessing calls arrived
// while a process call was inside the same plugin.
// `adiFixtureCompletedProcessCalls` counts successfully rendered nonempty
// blocks, so a passthrough fixture can prove it participated in a Session.
//
// Each voice is a sine at the note's pitch, with pressure as amplitude
// (0.25 + 0.75 p) and timbre as a 3rd harmonic (0.05 + 0.95 t) -- chosen so a
// dimension that never arrives still sounds, and reads "unchanged".
//
// ADR-0207: MPE and NoteExpr take kSample64, and Plain refuses it, so a host
// meets both answers in one bundle. A voice is computed in double either way
// and written at the width the host set up, so a 64-bit block holds samples
// no float can hold, and its 32-bit twin is that block rounded to float. The
// input passes through under the voices, so the host's input path is seen
// at each width too. A block whose symbolicSampleSize is not the one
// setupProcessing was given is refused, and writes nothing: the two widths
// share one union, and a host that mixes them up hands the plugin pointers
// to the wrong kind of sample. A hidden one-shot Refuse Block switch fails
// the process call it arrives in, for a host's error path.
//
// Built only against Steinberg's VST3 SDK (MIT, 2025), the copy JUCE carries.
// No JUCE code is used or linked.

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#endif
#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/base/ipluginbase.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivstevents.h>
#include <pluginterfaces/vst/ivstmidicontrollers.h>
#include <pluginterfaces/vst/ivstnoteexpression.h>
#include <pluginterfaces/vst/ivstparameterchanges.h>
#include <pluginterfaces/vst/ivstphysicalui.h>
#include <pluginterfaces/vst/ivstprocesscontext.h>
#include <pluginterfaces/vst/ivstunits.h>
#include <pluginterfaces/vst/vsttypes.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <type_traits>
#include "scanner_case_controls.hpp"

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

enum class Variant { Mpe, NoteExpr, Plain };

// Class ids. Arbitrary, fixed, and ours.
const TUID kMpeCid      = INLINE_UID(0xAD1E0001, 0x4D504531, 0x9F2A0C11, 0x00000001);
const TUID kNoteExprCid = INLINE_UID(0xAD1E0001, 0x4E4F5445, 0x9F2A0C11, 0x00000002);
const TUID kPlainCid    = INLINE_UID(0xAD1E0001, 0x504C4149, 0x9F2A0C11, 0x00000003);

constexpr NoteExpressionTypeID kTimbreType   = 100001;   ///< custom: named for PUI Y
constexpr NoteExpressionTypeID kPressureType = 100002;   ///< custom: named for PUI pressure

constexpr ParamID kBend = 1000, kPressure = 2000, kTimbre = 3000;   ///< + channel
constexpr ParamID kRpnMsb = 500, kRpnLsb = 501, kDataEntry = 502;    ///< channel 0
/// ADR-0110 d3: a knob the user can move inside the plugin's own window, and a
/// hidden switch a test flips to make the plugin perform that drag -- beginEdit,
/// forty performEdits, endEdit through the host's IComponentHandler -- exactly as
/// a real editor does. Drive also ECHOES a host set back with performEdit, as
/// some real plugins do, twice: at once (JUCE 9 hands a host set to the
/// controller synchronously, so this lands inside the host's own set) and
/// again when the deferred-echo switch is flipped (as a plugin's own timer
/// would), which is the case the host's echo guard exists for.
constexpr ParamID kDrive = 4000, kGestureTrigger = 4001, kDeferredEcho = 4002;
constexpr ParamID kPresetTrigger = 4003, kPatch = 4004, kDeferredRestart = 4005;   // ADR-0142
constexpr ParamID kSlowBlock = 4006;   // ADR-0089 d4: this process call stays 300 ms
constexpr ParamID kRefuseBlock = 4007; // ADR-0207: this process call fails, once
constexpr ParamID kSilentPatch = 4008; // ADR-0269 d8: an opaque editor change with no notification
constexpr int32 kExtraParams = 8;
constexpr auto kSlowBlockFor = std::chrono::milliseconds(300);

/// Plugin objects alive: one per instance a host created and has not yet
/// released all the way. `adiFixtureLiveSynths` reads it.
std::atomic<int> g_liveSynths{0};
/// setActive and setupProcessing calls made under a process call.
std::atomic<int> g_overlaps{0};
/// Process calls inside a plugin now, across every plugin object.
std::atomic<int> g_inProcess{0};
std::atomic<int> g_workerProcessCalls{0};
// Owned headless auxiliary-bus observations; never contribute to the output.
std::atomic<double> g_keyFirst{0}, g_keyLast{0};
std::atomic<int> g_keyChannels{0},g_mainInPlace{0};
std::atomic<int> g_auxiliaryBuffersValid{0}, g_auxiliarySinkSilent{0};
std::atomic<std::uint64_t> g_completedProcessCalls{0};
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
std::array<std::atomic<double>, 12> g_transport{};
// Raw input observations only. The synth's sound continues to ignore legacy MIDI.
std::array<std::array<std::atomic<int>, 6>, 8> g_legacyMidi{};
std::atomic<int> g_legacyMidiCount{0};
std::array<std::array<std::atomic<int>, 3>, 128> g_noteWire{};
std::atomic<int> g_noteWireCount{0};
std::atomic<bool> g_transpose{false};
std::atomic<double> g_mappedMemberBend{-1.0};
// SC-310: Drive as the PROCESSOR last received it, through IParameterChanges and nothing else. The
// fixture is one object, so its controller's own value would reach the sound without the host; a VST3
// that keeps its processor apart learns a value only this way, and this records exactly that.
std::atomic<double> g_processorDrive{-1.0};
std::atomic<double> g_processorMix{-1.0};
std::atomic<bool> g_xyFixture{false};
// SC-1692: a program selector which loads quietly, without restarting the component.
std::atomic<bool> g_quietPrograms{false};
std::atomic<int> g_processorProgram{-1};
constexpr ParamID kMix = 4010;
// SC-332: "Drive" is renamed on demand, as a plug-in renames a macro, and the host told so.
std::atomic<bool> g_driveRenamed{false};
// This fixture implements both interfaces with one method. JUCE asks the component first,
// then the controller, so each bit can independently refuse its turn in a capture.
std::atomic<unsigned> g_refusedStateStreams{0}, g_stateCalls{0};
IComponentHandler* g_lastHandler = nullptr;
constexpr double kPresetDrive7 = 0.45, kPresetDrive3 = 0.6;
constexpr int32 kStateBytes = 16;   // 'ADS1', the patch, Drive
constexpr char kStateMagic[4] = {'A', 'D', 'S', '1'};
constexpr double kDriveDefault = 0.2, kDriveDragTarget = 0.7;
constexpr int kDriveDragSteps = 40;

constexpr double kPi = 3.14159265358979323846;

void copy128(String128 dst, const char* src) {
    int i = 0;
    for (; src[i] != 0 && i < 127; ++i) dst[i] = static_cast<char16>(src[i]);
    dst[i] = 0;
}

bool same(const TUID a, const TUID b) { return std::memcmp(a, b, sizeof(TUID)) == 0; }

/// A member-channel bend word over 16383 -- the scale ADR-0097 sends -- to
/// semitones at `range`: 8192 steps below centre, 8191 above.
double bendSemitones(double norm, double range) {
    const double w = norm * 16383.0;
    return w >= 8192.0 ? (w - 8192.0) / 8191.0 * range : (w - 8192.0) / 8192.0 * range;
}

struct Voice {
    bool on = false;
    int key = 0;
    int channel = 0;
    int32 noteId = -1;
    double phase = 0.0;
    // NoteExpr: per note. Plain: pressure per note. MPE: read from the channel.
    double tuning = 0.0, pressure = 0.0, timbre = 0.0;
};

class Synth final : public IComponent,
                    public IAudioProcessor,
                    public IEditController,
                    public IMidiMapping,
                    public INoteExpressionController,
                    public INoteExpressionPhysicalUIMapping {
public:
    explicit Synth(Variant v) : variant_(v) {
        for (auto& b : bend_) b = 0.5;
        g_liveSynths.fetch_add(1);
    }
    // NOT virtual, and not `override` either: Steinberg's FUnknown has no
    // virtual destructor by design -- lifetime is `release()` calling
    // `delete this` on the concrete type, which this is, because the class is
    // final. A `virtual` here declares an override point that cannot exist,
    // which Apple clang reports as -Wunnecessary-virtual-specifier and
    // -Werror stops on. MSVC has no such warning, and this file had only ever
    // been compiled on Windows.
    ~Synth() { g_liveSynths.fetch_sub(1); }

    // --- FUnknown ----------------------------------------------------------
    tresult PLUGIN_API queryInterface(const TUID queried, void** obj) override {
        if (obj == nullptr) return kInvalidArgument;
        *obj = nullptr;
        if (FUnknownPrivate::iidEqual(queried, FUnknown::iid) || FUnknownPrivate::iidEqual(queried, IPluginBase::iid) ||
            FUnknownPrivate::iidEqual(queried, IComponent::iid))
            *obj = static_cast<IComponent*>(this);
        else if (FUnknownPrivate::iidEqual(queried, IAudioProcessor::iid))
            *obj = static_cast<IAudioProcessor*>(this);
        else if (FUnknownPrivate::iidEqual(queried, IEditController::iid))
            *obj = static_cast<IEditController*>(this);
        else if (FUnknownPrivate::iidEqual(queried, IMidiMapping::iid) && variant_ != Variant::NoteExpr)
            *obj = static_cast<IMidiMapping*>(this);
        else if (FUnknownPrivate::iidEqual(queried, INoteExpressionController::iid) && variant_ == Variant::NoteExpr)
            *obj = static_cast<INoteExpressionController*>(this);
        else if (FUnknownPrivate::iidEqual(queried, INoteExpressionPhysicalUIMapping::iid) &&
                 variant_ == Variant::NoteExpr)
            *obj = static_cast<INoteExpressionPhysicalUIMapping*>(this);
        if (*obj == nullptr) return kNoInterface;
        addRef();
        return kResultOk;
    }
    uint32 PLUGIN_API addRef() override { return ++refs_; }
    uint32 PLUGIN_API release() override {
        const uint32 r = --refs_;
        if (r == 0) delete this;
        return r;
    }

    // --- IPluginBase (shared by IComponent and IEditController) ------------
    tresult PLUGIN_API initialize(FUnknown*) override { return kResultOk; }
    tresult PLUGIN_API terminate() override { setComponentHandler(nullptr); return kResultOk; }

    // --- IComponent ------------------------------------------------------------
    tresult PLUGIN_API getControllerClassId(TUID) override { return kResultFalse; }   // we ARE it
    tresult PLUGIN_API setIoMode(IoMode) override { return kResultOk; }
    int32 PLUGIN_API getBusCount(MediaType type, BusDirection dir) override {
        if (type == kAudio) {
            if (variant_ == Variant::NoteExpr) return dir == kInput ? 4 : 3;
            return dir == kInput ? 2 : 1;
        }
        if (type == kEvent && (dir == kInput || g_transpose.load())) return 1;
        return 0;
    }
    tresult PLUGIN_API getBusInfo(MediaType type, BusDirection dir, int32 index, BusInfo& bus) override {
        if (index < 0 || index >= getBusCount(type, dir)) return kInvalidArgument;
        bus.mediaType = type;
        bus.direction = dir;
        bus.channelCount = type == kAudio ? busWidth(dir, index) : 16;
        copy128(bus.name, type == kEvent ? "Notes" : index == 0 ? (dir == kInput ? "In" : "Out")
                : dir == kOutput ? (index == 1 ? "Kick" : "Snare") : index == 1 ? "Key" : "Additional");
        bus.busType = index == 0 ? kMain : kAux;
        bool activeByDefault = index == 0 || (variant_ == Variant::Plain && index == 1);
        if (variant_ == Variant::NoteExpr)
            activeByDefault = activeByDefault || (dir == kInput ? index == 3 : index == 1);
        bus.flags = activeByDefault ? static_cast<uint32>(BusInfo::kDefaultActive) : 0u;
        return kResultOk;
    }
    tresult PLUGIN_API getRoutingInfo(RoutingInfo&, RoutingInfo&) override { return kNotImplemented; }
    tresult PLUGIN_API activateBus(MediaType type, BusDirection dir, int32 index, TBool enabled) override {
        if (index < 0 || index >= getBusCount(type, dir)) return kInvalidArgument;
        if (type == kAudio) {
            auto& buses = dir == kInput ? inputsActive_ : outputsActive_;
            buses[static_cast<std::size_t>(index)] = enabled != 0;
        }
        return kResultOk;
    }
    /// Deactivated, it forgets its voices, as real plugins do: a host that
    /// reactivates one (a new rate, or a new sample size) starts it silent.
    tresult PLUGIN_API setActive(TBool state) override {
        if (inProcess_.load()) g_overlaps.fetch_add(1);
        if (!state) voices_.fill(Voice{});
        return kResultOk;
    }
    // ADR-0142. One override serves IComponent and IEditController alike: this
    // class is both, so JUCE saves the same bytes twice and loads them twice.
    tresult PLUGIN_API setState(IBStream* stream) override {
        if (stream == nullptr) return kInvalidArgument;
        unsigned char b[kStateBytes] = {};
        int32 got = 0;
        if (stream->read(b, kStateBytes, &got) != kResultOk || got != kStateBytes) return kResultFalse;
        if (std::memcmp(b, kStateMagic, sizeof kStateMagic) != 0) {
            if (g_quietPrograms.load()) patch_ = 99; // Partial update before refusing controller state.
            return kResultFalse;
        }
        int32 patch = 0;
        double drive = 0.0;
        std::memcpy(&patch, b + 4, sizeof patch);
        std::memcpy(&drive, b + 8, sizeof drive);
        patch_ = patch;
        drive_ = drive;
        // A plug-in may announce that every value moved, or load quietly.
        if (!g_quietPrograms.load() && handler_ != nullptr) handler_->restartComponent(kParamValuesChanged);
        return kResultOk;
    }
    tresult PLUGIN_API getState(IBStream* stream) override {
        if (stream == nullptr) return kInvalidArgument;
        const auto refused = g_refusedStateStreams.load(std::memory_order_relaxed);
        if ((refused & 4u) != 0) {
            // Seek only: the host must reject the snapshot before any state change.
            (void)stream->seek(int64{1} << 40, IBStream::kIBSeekSet, nullptr);
            return kResultFalse;
        }
        if (refused != 0) {
            const auto call = g_stateCalls.fetch_add(1, std::memory_order_relaxed);
            if ((refused & (1u << (call % 2u))) != 0) return kResultFalse;
        }
        unsigned char b[kStateBytes] = {};
        std::memcpy(b, kStateMagic, sizeof kStateMagic);
        const int32 patch = patch_;
        std::memcpy(b + 4, &patch, sizeof patch);
        std::memcpy(b + 8, &drive_, sizeof drive_);
        int32 put = 0;
        return (stream->write(b, kStateBytes, &put) == kResultOk && put == kStateBytes) ? kResultOk
                                                                                     : kResultFalse;
    }

    // --- IAudioProcessor -----------------------------------------------------
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement*, int32, SpeakerArrangement* outs,
                                          int32 numOuts) override {
        if (numOuts != getBusCount(kAudio, kOutput) || outs == nullptr || outs[0] != SpeakerArr::kStereo)
            return kResultFalse;
        for (int32 i = 1; i < numOuts; ++i) {
            if (outs[i] != SpeakerArr::kMono && outs[i] != SpeakerArr::kEmpty) return kResultFalse;
        }
        return kResultTrue;
    }
    tresult PLUGIN_API getBusArrangement(BusDirection dir, int32 index, SpeakerArrangement& arr) override {
        if (index < 0 || index >= getBusCount(kAudio, dir)) return kInvalidArgument;
        arr = busWidth(dir, index) == 1 ? SpeakerArr::kMono : SpeakerArr::kStereo;
        return kResultOk;
    }
    tresult PLUGIN_API canProcessSampleSize(int32 size) override {
        if (size == kSample32) return kResultTrue;
        return size == kSample64 && variant_ != Variant::Plain ? kResultTrue : kResultFalse;
    }
    uint32 PLUGIN_API getLatencySamples() override { return 0; }
    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
        if (inProcess_.load()) g_overlaps.fetch_add(1);
        if (canProcessSampleSize(setup.symbolicSampleSize) != kResultTrue) return kResultFalse;
        sampleRate_ = setup.sampleRate > 0.0 ? setup.sampleRate : 48000.0;
        maxBlock_ = setup.maxSamplesPerBlock;
        sampleSize_ = setup.symbolicSampleSize;
        processMode_ = setup.processMode;
        return kResultOk;
    }
    tresult PLUGIN_API setProcessing(TBool) override { return kResultOk; }
    uint32 PLUGIN_API getTailSamples() override { return 0; }

    tresult PLUGIN_API process(ProcessData& data) override {
        if (std::this_thread::get_id() != ownerThread_) ++g_workerProcessCalls;
        struct Inside {
            std::atomic<bool>& flag;
            explicit Inside(std::atomic<bool>& f) : flag(f) { flag = true; g_inProcess.fetch_add(1); }
            ~Inside() { g_inProcess.fetch_sub(1); flag = false; }
        } inside(inProcess_);
        if (data.numSamples > maxBlock_) return kInvalidArgument;
        if (data.symbolicSampleSize != sampleSize_) return kInvalidArgument;
        if (variant_ == Variant::NoteExpr && data.numSamples > 0) {
            const bool valid = sampleSize_ == kSample64 ? extraBuses<double>(data) : extraBuses<float>(data);
            g_auxiliaryBuffersValid.store(valid ? 1 : 0, std::memory_order_relaxed);
            if (!valid) return kInvalidArgument;
        }
        if (g_transpose.load() && data.inputEvents && data.outputEvents) {
            for (int32 i = 0; i < data.inputEvents->getEventCount(); ++i) {
                Event e{};
                if (data.inputEvents->getEvent(i, e) != kResultOk) continue;
                if (e.type == Event::kNoteOnEvent && (e.noteOn.pitch == 60 || e.noteOn.pitch == 65)) {
                    e.noteOn.noteId = e.noteOn.pitch == 60 ? 47 : 48;
                    e.noteOn.pitch += 12; e.noteOn.channel = 2;
                } else if (e.type == Event::kNoteOffEvent && (e.noteOff.pitch == 60 || e.noteOff.pitch == 65)) {
                    e.noteOff.noteId = e.noteOff.pitch == 60 ? 47 : 48;
                    e.noteOff.pitch += 12; e.noteOff.channel = 2;
                } else continue;
                e.sampleOffset += 7;
                data.outputEvents->addEvent(e);
            }
        }
        if (const auto* context = data.processContext) {
            const std::array<double, 12> fields{
                static_cast<double>(context->state), context->sampleRate,
                static_cast<double>(context->projectTimeSamples), context->projectTimeMusic,
                context->barPositionMusic, context->cycleStartMusic, context->cycleEndMusic,
                context->tempo, static_cast<double>(context->timeSigNumerator),
                static_cast<double>(context->timeSigDenominator),
                static_cast<double>(data.processMode), static_cast<double>(processMode_)};
            for (std::size_t i = 0; i < fields.size(); ++i)
                g_transport[i].store(fields[i], std::memory_order_relaxed);
        } else {
            g_transport.front().store(-1.0, std::memory_order_relaxed);
        }
        g_mappedMemberBend.store(-1.0, std::memory_order_relaxed);
        applyParameters(data.inputParameterChanges);
        if (refuse_) { refuse_ = false; return kResultFalse; }
        if (slow_) {
            slow_ = false;
            std::this_thread::sleep_for(kSlowBlockFor);
        }
        applyEvents(data.inputEvents);
        bool inPlace=data.numInputs>0 && data.numOutputs>0 && data.inputs[0].numChannels==data.outputs[0].numChannels;
        if(inPlace)for(int32 c=0;c<data.inputs[0].numChannels;++c) {
            if(data.symbolicSampleSize==kSample64)inPlace=inPlace && data.inputs[0].channelBuffers64[c]==data.outputs[0].channelBuffers64[c];
            else inPlace=inPlace && data.inputs[0].channelBuffers32[c]==data.outputs[0].channelBuffers32[c];
        }
        g_mainInPlace=inPlace?1:0;
        g_keyChannels = data.numInputs > 1 ? data.inputs[1].numChannels : 0;
        g_keyFirst = 0; g_keyLast = 0;
        if (data.numInputs > 1 && data.inputs[1].numChannels > 0 && data.numSamples > 0) {
            const auto& key = data.inputs[1];
            const auto lastChannel = key.numChannels - 1;
            if (data.symbolicSampleSize == kSample64 && key.channelBuffers64) {
                g_keyFirst = key.channelBuffers64[0][0];
                g_keyLast = key.channelBuffers64[lastChannel][data.numSamples-1];
            } else if (key.channelBuffers32) {
                g_keyFirst = key.channelBuffers32[0][0];
                g_keyLast = key.channelBuffers32[lastChannel][data.numSamples-1];
            }
        }
        render(data);
        if (data.numSamples > 0) g_completedProcessCalls.fetch_add(1, std::memory_order_relaxed);
        return kResultOk;
    }

    // --- IEditController ------------------------------------------------------
    tresult PLUGIN_API setComponentState(IBStream*) override { return kResultOk; }
    /// The expression parameters each variant had before ADR-0110's two were added.
    int32 baseParameterCount() const {
        if (variant_ == Variant::Mpe) return 16 * 3 + 3;
        if (variant_ == Variant::Plain) return 1;
        return 0;
    }
    int32 PLUGIN_API getParameterCount() override { return baseParameterCount() + kExtraParams + (g_xyFixture.load() ? 1 : 0); }
    tresult PLUGIN_API getParameterInfo(int32 index, ParameterInfo& info) override {
        if (index < 0 || index >= getParameterCount()) return kInvalidArgument;
        info = ParameterInfo{};
        char name[64];
        if (index >= baseParameterCount()) {
            const int32 k = index - baseParameterCount();
            if (k == kExtraParams) {
                info.id = kMix;
                copy128(info.title, "Mix");
                copy128(info.shortTitle, "Mix");
                info.flags = ParameterInfo::kCanAutomate;
                return kResultOk;
            }
            static constexpr ParamID ids[kExtraParams] = {kDrive, kGestureTrigger, kDeferredEcho,
                                                          kPresetTrigger, kPatch, kDeferredRestart,
                                                          kSlowBlock, kRefuseBlock};
            static constexpr const char* titles[kExtraParams] = {
                "Drive", "Gesture Trigger", "Deferred Echo", "Preset Trigger", "Patch", "Deferred Restart",
                "Slow Block", "Refuse Block"};
            static constexpr const char* shorts[kExtraParams] = {"Drive", "Trigger", "Echo", "Preset",
                                                                 "Patch", "Restart", "Slow", "Refuse"};
            const bool drive = k == 0;
            info.id = ids[k];
            const bool renamed = drive && g_driveRenamed.load(std::memory_order_relaxed);
            copy128(info.title, renamed ? "Macro 1" : titles[k]);
            copy128(info.shortTitle, renamed ? "Macro 1" : shorts[k]);
            info.defaultNormalizedValue = drive ? kDriveDefault : 0.0;
            info.unitId = kRootUnitId;
            info.flags = drive ? ParameterInfo::kCanAutomate
                               : (ids[k] == kPatch ? ParameterInfo::kIsHidden | ParameterInfo::kIsReadOnly
                                                   : ParameterInfo::kIsHidden);
            if (info.id == kPatch && g_quietPrograms.load()) {
                info.flags = ParameterInfo::kIsProgramChange;
                info.stepCount = 127;
            }
            return kResultOk;
        }
        if (index < 48) {
            const int kind = index / 16, ch = index % 16;
            const ParamID base = kind == 0 ? kBend : (kind == 1 ? kPressure : kTimbre);
            info.id = base + static_cast<ParamID>(ch);
            std::snprintf(name, sizeof name, "%s %d", kind == 0 ? "Bend" : (kind == 1 ? "Pressure" : "CC74"), ch + 1);
            info.defaultNormalizedValue = kind == 0 ? 0.5 : 0.0;
        } else {
            info.id = kRpnMsb + static_cast<ParamID>(index - 48);
            std::snprintf(name, sizeof name, "CC%d", index == 48 ? 101 : (index == 49 ? 100 : 6));
        }
        copy128(info.title, name);
        copy128(info.shortTitle, name);
        info.unitId = kRootUnitId;
        info.flags = ParameterInfo::kIsHidden;
        return kResultOk;
    }
    tresult PLUGIN_API getParamStringByValue(ParamID, ParamValue v, String128 s) override {
        char b[32];
        std::snprintf(b, sizeof b, "%.4f", v);
        copy128(s, b);
        return kResultOk;
    }
    tresult PLUGIN_API getParamValueByString(ParamID, TChar*, ParamValue&) override { return kResultFalse; }
    ParamValue PLUGIN_API normalizedParamToPlain(ParamID, ParamValue v) override { return v; }
    ParamValue PLUGIN_API plainParamToNormalized(ParamID, ParamValue v) override { return v; }
    ParamValue PLUGIN_API getParamNormalized(ParamID id) override {
        if (id == kMix) return mix_;
        if (id == kDrive) return drive_;
        if (id == kPatch) return patch_ / 127.0;
        return 0.0;
    }
    tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue v) override {
        if (id == kMix) { mix_ = v; return kResultOk; }
        if (id == kDrive) {
            const bool changed = std::fabs(v - drive_) > 1e-9;
            drive_ = v;
            // The echo: tell the host about the value it just set. Harmless to a
            // careful host, an extra undo step to a careless one.
            if (changed && !dragging_) {
                pendingEcho_ = v;
                hasPendingEcho_ = true;
                if (handler_ != nullptr) handler_->performEdit(kDrive, v);
            }
            return kResultOk;
        }
        if (id == kSilentPatch || (id == kPatch && g_quietPrograms.load())) {
            patch_ = static_cast<int32>(std::lround(std::clamp(v, 0.0, 1.0) * 127.0));
            return kResultOk;
        }
        if (id == kPresetTrigger && v > 0.5) {
            // The user picks a preset in the plugin's own browser: a new patch,
            // and Drive moved with no gesture and no performEdit. The plugin
            // only says, afterwards, that every value may have changed.
            patch_ = patch_ == 7 ? 3 : 7;
            drive_ = patch_ == 7 ? kPresetDrive7 : kPresetDrive3;
            if (handler_ != nullptr) handler_->restartComponent(kParamValuesChanged);
            return kResultOk;
        }
        if (id == kDeferredRestart && v > 0.5) {
            if (handler_ != nullptr) handler_->restartComponent(kParamValuesChanged);
            return kResultOk;
        }
        if (id == kDeferredEcho && v > 0.5 && hasPendingEcho_ && handler_ != nullptr) {
            hasPendingEcho_ = false;
            handler_->performEdit(kDrive, pendingEcho_);
            return kResultOk;
        }
        if (id == kGestureTrigger && v > 0.5 && handler_ != nullptr && !dragging_) {
            // The user's drag, as an editor reports it.
            dragging_ = true;
            const double from = drive_;
            handler_->beginEdit(kDrive);
            for (int i = 1; i <= kDriveDragSteps; ++i) {
                drive_ = from + (kDriveDragTarget - from) * i / kDriveDragSteps;
                handler_->performEdit(kDrive, drive_);
            }
            handler_->endEdit(kDrive);
            dragging_ = false;
        }
        return kResultOk;
    }
    tresult PLUGIN_API setComponentHandler(IComponentHandler* h) override {
        if (h == handler_) return kResultOk;
        if (handler_ != nullptr) handler_->release();
        handler_ = h;
        if (handler_ != nullptr) handler_->addRef();
        g_lastHandler = handler_;
        return kResultOk;
    }
    IPlugView* PLUGIN_API createView(FIDString) override { return nullptr; }

    // --- IMidiMapping --------------------------------------------------------
    tresult PLUGIN_API getMidiControllerAssignment(int32 bus, int16 channel, CtrlNumber ctrl,
                                                   ParamID& id) override {
        if (bus != 0 || channel < 0 || channel > 15) return kResultFalse;
        if (variant_ == Variant::Plain) {
            if (channel == 0 && ctrl == kPitchBend) { id = kBend; return kResultTrue; }
            return kResultFalse;
        }
        const auto ch = static_cast<ParamID>(channel);
        if (ctrl == kPitchBend)  { id = kBend + ch; return kResultTrue; }
        if (ctrl == kAfterTouch) { id = kPressure + ch; return kResultTrue; }
        if (ctrl == 74)          { id = kTimbre + ch; return kResultTrue; }
        if (channel == 0 && ctrl == 101) { id = kRpnMsb; return kResultTrue; }
        if (channel == 0 && ctrl == 100) { id = kRpnLsb; return kResultTrue; }
        if (channel == 0 && ctrl == 6)   { id = kDataEntry; return kResultTrue; }
        return kResultFalse;
    }

    // --- INoteExpressionController ---------------------------------------------
    int32 PLUGIN_API getNoteExpressionCount(int32 bus, int16) override { return bus == 0 ? 3 : 0; }
    tresult PLUGIN_API getNoteExpressionInfo(int32 bus, int16, int32 index, NoteExpressionTypeInfo& info) override {
        if (bus != 0 || index < 0 || index > 2) return kInvalidArgument;
        info = NoteExpressionTypeInfo{};
        const NoteExpressionTypeID ids[3] = {kTuningTypeID, kTimbreType, kPressureType};
        const char* names[3] = {"Tuning", "Timbre", "Pressure"};
        info.typeId = ids[index];
        copy128(info.title, names[index]);
        copy128(info.shortTitle, names[index]);
        info.valueDesc.defaultValue = index == 0 ? 0.5 : 0.0;
        info.valueDesc.minimum = 0.0;
        info.valueDesc.maximum = 1.0;
        info.associatedParameterId = kNoParamId;
        info.flags = index == 0 ? NoteExpressionTypeInfo::kIsBipolar : 0;
        return kResultOk;
    }
    tresult PLUGIN_API getNoteExpressionStringByValue(int32, int16, NoteExpressionTypeID, NoteExpressionValue v,
                                                      String128 s) override {
        char b[32];
        std::snprintf(b, sizeof b, "%.4f", v);
        copy128(s, b);
        return kResultOk;
    }
    tresult PLUGIN_API getNoteExpressionValueByString(int32, int16, NoteExpressionTypeID, const TChar*,
                                                      NoteExpressionValue&) override {
        return kResultFalse;
    }

    // --- INoteExpressionPhysicalUIMapping --------------------------------------
    tresult PLUGIN_API getPhysicalUIMapping(int32 bus, int16, PhysicalUIMapList& list) override {
        if (bus != 0) return kResultFalse;
        for (uint32 i = 0; i < list.count; ++i) {
            PhysicalUIMap& m = list.map[i];
            if (m.physicalUITypeID == kPUIXMovement)      m.noteExpressionTypeID = kTuningTypeID;
            else if (m.physicalUITypeID == kPUIYMovement) m.noteExpressionTypeID = kTimbreType;
            else if (m.physicalUITypeID == kPUIPressure)  m.noteExpressionTypeID = kPressureType;
            else                                          m.noteExpressionTypeID = kInvalidTypeID;
        }
        return kResultOk;
    }

private:
    void applyParameters(IParameterChanges* changes) {
        if (changes == nullptr) return;
        const int32 n = changes->getParameterCount();
        for (int32 i = 0; i < n; ++i) {
            IParamValueQueue* q = changes->getParameterData(i);
            if (q == nullptr) continue;
            const ParamID id = q->getParameterId();
            const int32 points = q->getPointCount();
            for (int32 p = 0; p < points; ++p) {
                int32 offset = 0;
                ParamValue v = 0.0;
                if (q->getPoint(p, offset, v) != kResultOk) continue;
                if (id == kBend + 1)
                    g_mappedMemberBend.store(v, std::memory_order_relaxed);
                setParameter(id, v);
            }
        }
    }

    void setParameter(ParamID id, double v) {
        if (id >= kBend && id < kBend + 16)         bend_[id - kBend] = v;
        else if (id >= kPressure && id < kPressure + 16) pressure_[id - kPressure] = v;
        else if (id >= kTimbre && id < kTimbre + 16)     timbre_[id - kTimbre] = v;
        else if (id == kRpnMsb)   rpnMsb_ = static_cast<int>(std::lround(v * 127.0));
        else if (id == kRpnLsb)   rpnLsb_ = static_cast<int>(std::lround(v * 127.0));
        else if (id == kDataEntry && rpnMsb_ == 0 && rpnLsb_ == 6)
            memberBend_ = std::lround(v * 127.0) > 0 ? 48.0 : 2.0;   // the MCM: MPE's +/-48
        else if (id == kDrive) g_processorDrive.store(v, std::memory_order_relaxed);
        else if (id == kPatch) g_processorProgram.store(static_cast<int>(std::lround(127.0 * v)));
        else if (id == kMix) g_processorMix.store(v, std::memory_order_relaxed);
        else if (id == kSlowBlock && v > 0.5) slow_ = true;
        else if (id == kRefuseBlock && v > 0.5) refuse_ = true;
    }

    Voice* voiceFor(int32 noteId, int key, int channel) {
        for (auto& v : voices_)
            if (v.on && (noteId >= 0 ? v.noteId == noteId : (v.key == key && v.channel == channel))) return &v;
        return nullptr;
    }

    void applyEvents(IEventList* events) {
        g_legacyMidiCount.store(0, std::memory_order_relaxed);
        g_noteWireCount.store(0, std::memory_order_relaxed);
        if (events == nullptr) return;
        int legacyCount = 0;
        int noteCount = 0;
        // Observe the wire before the synth's smaller audible voice pool.
        const auto captureNote = [&](int32 id, int16 channel, bool on) {
            if (noteCount < static_cast<int>(g_noteWire.size())) {
                auto& row = g_noteWire[static_cast<std::size_t>(noteCount)];
                row[0].store(id, std::memory_order_relaxed);
                row[1].store(channel, std::memory_order_relaxed);
                row[2].store(on ? 1 : 0, std::memory_order_relaxed);
            }
            ++noteCount;
        };
        const int32 n = events->getEventCount();
        for (int32 i = 0; i < n; ++i) {
            Event e{};
            if (events->getEvent(i, e) != kResultOk) continue;
            switch (e.type) {
                case Event::kNoteOnEvent: {
                    captureNote(e.noteOn.noteId, e.noteOn.channel, true);
                    Voice* v = nullptr;
                    for (auto& c : voices_) if (!c.on) { v = &c; break; }
                    if (v == nullptr) break;
                    *v = Voice{};
                    v->on = true;
                    v->key = e.noteOn.pitch;
                    v->channel = e.noteOn.channel;
                    v->noteId = e.noteOn.noteId;
                    break;
                }
                case Event::kNoteOffEvent:
                    captureNote(e.noteOff.noteId, e.noteOff.channel, false);
                    if (Voice* v = voiceFor(e.noteOff.noteId, e.noteOff.pitch, e.noteOff.channel)) v->on = false;
                    break;
                case Event::kPolyPressureEvent:
                    if (variant_ == Variant::Plain)
                        for (auto& v : voices_)
                            if (v.on && v.key == e.polyPressure.pitch) v.pressure = e.polyPressure.pressure;
                    break;
                case Event::kNoteExpressionValueEvent:
                    if (variant_ == Variant::NoteExpr)
                        for (auto& v : voices_) {
                            if (!v.on || v.noteId != e.noteExpressionValue.noteId) continue;
                            const double x = e.noteExpressionValue.value;
                            if (e.noteExpressionValue.typeId == kTuningTypeID) v.tuning = 240.0 * (x - 0.5);
                            else if (e.noteExpressionValue.typeId == kTimbreType) v.timbre = x;
                            else if (e.noteExpressionValue.typeId == kPressureType) v.pressure = x;
                        }
                    break;
                case Event::kLegacyMIDICCOutEvent:
                    if (legacyCount < static_cast<int>(g_legacyMidi.size())) {
                        const auto& cc = e.midiCCOut;
                        const std::array<int, 6> fields{e.busIndex, e.sampleOffset, cc.channel,
                                                        cc.controlNumber, cc.value, cc.value2};
                        auto& dest = g_legacyMidi[static_cast<std::size_t>(legacyCount)];
                        for (std::size_t j = 0; j < fields.size(); ++j)
                            dest[j].store(fields[j], std::memory_order_relaxed);
                    }
                    ++legacyCount;
                    break;
                default:
                    break;
            }
        }
        g_legacyMidiCount.store(legacyCount, std::memory_order_relaxed);
        g_noteWireCount.store(noteCount, std::memory_order_relaxed);
    }

    int32 busWidth(BusDirection dir, int32 index) const noexcept {
        if (variant_ == Variant::Plain && index == 1) return 1;
        if (variant_ == Variant::NoteExpr && index > 0 && (dir == kOutput || index > 1)) return 1;
        return 2;
    }

    template <typename Sample>
    static Sample** channels(AudioBusBuffers& bus) {
        if constexpr (std::is_same_v<Sample, double>) return bus.channelBuffers64;
        else return bus.channelBuffers32;
    }

    template <typename Sample>
    bool extraBuses(ProcessData& data) {
        if (!data.inputs || !data.outputs || data.numInputs != 4 || data.numOutputs != 3 ||
            !inputsActive_[0] || inputsActive_[2] || !inputsActive_[3] ||
            !outputsActive_[0] || !outputsActive_[1])
            return false;
        for (const auto direction : {kInput, kOutput}) {
            auto* buses = direction == kInput ? data.inputs : data.outputs;
            const auto& active = direction == kInput ? inputsActive_ : outputsActive_;
            for (int32 i = 0; i < getBusCount(kAudio, direction); ++i) {
                const int32 expected = active[static_cast<std::size_t>(i)] ? busWidth(direction, i) : 0;
                auto** pointers = channels<Sample>(buses[i]);
                if (buses[i].numChannels != expected || (expected == 0) != (pointers == nullptr))
                    return false;
                for (int32 c = 0; c < expected; ++c) {
                    if (!pointers[c]) return false;
                }
            }
        }
        auto* sink = channels<Sample>(data.outputs[1])[0];
        const auto* extra = channels<Sample>(data.inputs[3])[0];
        for (int32 i = 0; i < data.numInputs; ++i) {
            for (int32 c = 0; c < data.inputs[i].numChannels; ++c) {
                if (sink == channels<Sample>(data.inputs[i])[c]) return false;
            }
        }
        for (int32 c = 0; c < data.outputs[0].numChannels; ++c) {
            if (sink == channels<Sample>(data.outputs[0])[c]) return false;
        }
        bool silent = true;
        for (int32 frame = 0; frame < data.numSamples; ++frame) {
            if (extra[frame] != Sample{}) return false;
            silent = silent && sink[frame] == Sample{};
            sink[frame] = static_cast<Sample>(0.75);
        }
        if (outputsActive_[2])
            std::fill_n(channels<Sample>(data.outputs[2])[0], data.numSamples, static_cast<Sample>(-0.25));
        g_auxiliarySinkSilent.store(silent ? 1 : 0, std::memory_order_relaxed);
        return true;
    }

    void render(ProcessData& data) {
        if (data.numOutputs < 1 || data.outputs == nullptr) return;
        AudioBusBuffers& out = data.outputs[0];
        const AudioBusBuffers* in = data.numInputs > 0 ? data.inputs : nullptr;
        const int32 numIn = in != nullptr ? in->numChannels : 0;
        if (data.symbolicSampleSize == kSample64) {
            if (out.channelBuffers64 != nullptr)
                renderInto(in != nullptr ? in->channelBuffers64 : nullptr, numIn, out.channelBuffers64,
                           out.numChannels, data.numSamples);
        } else if (out.channelBuffers32 != nullptr) {
            renderInto(in != nullptr ? in->channelBuffers32 : nullptr, numIn, out.channelBuffers32,
                       out.numChannels, data.numSamples);
        }
    }

    /// The input passes through under the voices, as an instrument with an
    /// audio input may mix it. In place when the host hands one buffer for both.
    template <typename Sample>
    void renderInto(Sample** in, int32 numIn, Sample** chans, int32 numChannels, int32 frames) {
        const auto bytes = sizeof(Sample) * static_cast<size_t>(frames);
        for (int32 c = 0; c < numChannels; ++c) {
            if (chans[c] == nullptr) continue;
            const Sample* src = (in != nullptr && c < numIn) ? in[c] : nullptr;
            if (src == nullptr) std::memset(chans[c], 0, bytes);
            else if (src != chans[c]) std::memcpy(chans[c], src, bytes);
        }
        for (auto& v : voices_) {
            if (!v.on) continue;
            const auto ch = static_cast<size_t>(v.channel & 15);
            double semis = 0.0, p = 0.0, t = 0.0;
            if (variant_ == Variant::Mpe) {
                semis = bendSemitones(bend_[ch], memberBend_);
                p = pressure_[ch];
                t = timbre_[ch];
            } else {
                semis = v.tuning;
                p = v.pressure;
                t = v.timbre;
            }
            const double hz = 440.0 * std::pow(2.0, (v.key + semis - 69.0) / 12.0);
            const double step = 2.0 * kPi * hz / sampleRate_;
            const double amp = 0.3 * (0.25 + 0.75 * p);
            const double third = 0.05 + 0.95 * t;
            for (int32 i = 0; i < frames; ++i) {
                const auto s = static_cast<Sample>(amp * (std::sin(v.phase) + third * std::sin(3.0 * v.phase)));
                for (int32 c = 0; c < numChannels; ++c)
                    if (chans[c] != nullptr) chans[c][i] += s;
                v.phase += step;
                if (v.phase > 2.0 * kPi) v.phase -= 2.0 * kPi;
            }
        }
    }

    Variant variant_;
    const std::thread::id ownerThread_ = std::this_thread::get_id();
    std::array<bool, 4> inputsActive_{}, outputsActive_{};
    std::atomic<uint32> refs_{1};
    IComponentHandler* handler_ = nullptr;   ///< the host's, held with a reference
    double drive_ = kDriveDefault;
    double mix_ = 0.0;
    int32 patch_ = 0;                        ///< ADR-0142: state no parameter carries
    bool dragging_ = false;
    double pendingEcho_ = 0.0;
    bool hasPendingEcho_ = false;
    double sampleRate_ = 48000.0;
    int32 maxBlock_ = 0;                     ///< setupProcessing's maxSamplesPerBlock
    int32 sampleSize_ = kSample32;           ///< ADR-0207: what setupProcessing was given
    int32 processMode_ = kRealtime;
    bool refuse_ = false;                    ///< ADR-0207: fail this process call
    bool slow_ = false;                      ///< ADR-0089 d4: hold this process call
    std::atomic<bool> inProcess_{false};     ///< a process call is inside
    std::array<Voice, 16> voices_{};
    std::array<double, 16> bend_{}, pressure_{}, timbre_{};
    int rpnMsb_ = 127, rpnLsb_ = 127;
    double memberBend_ = 2.0;          ///< +/-2 until a Configuration Message arrives
};

class Factory final : public IPluginFactory2 {
public:
    tresult PLUGIN_API queryInterface(const TUID queried, void** obj) override {
        if (obj == nullptr) return kInvalidArgument;
        if (FUnknownPrivate::iidEqual(queried, FUnknown::iid) || FUnknownPrivate::iidEqual(queried, IPluginFactory::iid) ||
            FUnknownPrivate::iidEqual(queried, IPluginFactory2::iid)) {
            *obj = static_cast<IPluginFactory2*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }      // static: lives as long as the module
    uint32 PLUGIN_API release() override { return 1; }

    tresult PLUGIN_API getFactoryInfo(PFactoryInfo* info) override {
        scanner_case::receipt("getFactoryInfo");
        if (info == nullptr) return kInvalidArgument;
        *info = PFactoryInfo{};
        std::snprintf(info->vendor, sizeof info->vendor, "adi_daw tests");
        std::snprintf(info->url, sizeof info->url, "https://github.com/arieladi/Adi");
        info->flags = PFactoryInfo::kNoFlags;
        return kResultOk;
    }
    int32 PLUGIN_API countClasses() override {
        scanner_case::receipt("countClasses");
        return scanner_case::enabled()?(scanner_case::option("ADI_SCAN_ONE_CLASS")?1:2):3;
    }
    tresult PLUGIN_API getClassInfo(int32 index, PClassInfo* info) override {
        scanner_case::receipt("getClassInfo");
        PClassInfo2 i2{};
        if (getClassInfo2(index, &i2) != kResultOk || info == nullptr) return kInvalidArgument;
        *info = PClassInfo{};
        std::memcpy(info->cid, i2.cid, sizeof(TUID));
        info->cardinality = i2.cardinality;
        std::memcpy(info->category, i2.category, sizeof info->category);
        std::memcpy(info->name, i2.name, sizeof info->name);
        return kResultOk;
    }
    tresult PLUGIN_API getClassInfo2(int32 index, PClassInfo2* info) override {
        scanner_case::receipt("getClassInfo2");
        if (info == nullptr || index < 0 || index > 2) return kInvalidArgument;
        *info = PClassInfo2{};
        const TUID* cids[3] = {&kMpeCid, &kNoteExprCid, &kPlainCid};
        const char* names[3] = {"ADI Test MPE", "ADI Test NoteExpr", "ADI Test Plain"};
        std::memcpy(info->cid, *cids[index], sizeof(TUID));
        info->cardinality = PClassInfo::kManyInstances;
        std::snprintf(info->category, sizeof info->category, "%s", kVstAudioEffectClass);
        std::snprintf(info->name, sizeof info->name, "%s", names[index]);
        std::snprintf(info->subCategories, sizeof info->subCategories, "%s", g_transpose.load() ? "Fx" : "Instrument|Synth");
        std::snprintf(info->vendor, sizeof info->vendor, "adi_daw tests");
        std::snprintf(info->version, sizeof info->version, "%s",
            scanner_case::enabled() && scanner_case::option("ADI_SCAN_VERSION_TWO")?"2.0.0":"1.0.0");
        std::snprintf(info->sdkVersion, sizeof info->sdkVersion, "%s", kVstVersionString);
        return kResultOk;
    }
    tresult PLUGIN_API createInstance(FIDString cid, FIDString wanted, void** obj) override {
        scanner_case::receipt("createInstance");
        if (obj == nullptr) return kInvalidArgument;
        *obj = nullptr;
        TUID want;
        std::memcpy(want, cid, sizeof(TUID));
        Synth* s = nullptr;
        if (same(want, kMpeCid)) s = new Synth(Variant::Mpe);
        else if (same(want, kNoteExprCid)) s = new Synth(Variant::NoteExpr);
        else if (same(want, kPlainCid)) s = new Synth(Variant::Plain);
        if (s == nullptr) return kNoInterface;
        TUID asked;
        std::memcpy(asked, wanted, sizeof(TUID));
        const tresult r = s->queryInterface(asked, obj);
        s->release();                  // the query holds the reference now, or nothing does
        return r;
    }
};

}  // namespace

extern "C" SMTG_EXPORT_SYMBOL IPluginFactory* PLUGIN_API GetPluginFactory() {
    scanner_case::receipt("GetPluginFactory");
    if(scanner_case::enabled()) {
        const auto failure=scanner_case::option("ADI_SCAN_FAIL");
        if(failure==1)return nullptr;
        if(failure==2)std::this_thread::sleep_for(std::chrono::seconds(15));
        if(failure==3)std::_Exit(73);
    }
    static Factory factory;
    return &factory;
}

/// Not part of the format: a test's window onto the plugin objects alive.
extern "C" SMTG_EXPORT_SYMBOL void adiFixtureTranspose(bool on) { g_transpose.store(on); }
extern "C" SMTG_EXPORT_SYMBOL int adiFixtureLiveSynths() { return g_liveSynths.load(); }
extern "C" SMTG_EXPORT_SYMBOL int adiFixtureOverlaps() { return g_overlaps.load(); }
extern "C" SMTG_EXPORT_SYMBOL int adiFixtureInProcess() { return g_inProcess.load(); }
extern "C" SMTG_EXPORT_SYMBOL int adiFixtureWorkerProcessCalls() { return g_workerProcessCalls.load(); }
extern "C" SMTG_EXPORT_SYMBOL std::uint64_t adiFixtureCompletedProcessCalls() {
    return g_completedProcessCalls.load(std::memory_order_relaxed);
}
extern "C" SMTG_EXPORT_SYMBOL void adiFixtureQuietPrograms(int enabled) {
    g_processorProgram.store(-1);
    g_quietPrograms.store(enabled != 0);
}
extern "C" SMTG_EXPORT_SYMBOL int adiFixtureProcessorProgram() { return g_processorProgram.load(); }
extern "C" SMTG_EXPORT_SYMBOL void adiFixtureRefuseStateStreams(unsigned streams) {
    g_stateCalls.store(0, std::memory_order_relaxed);
    g_refusedStateStreams.store(streams, std::memory_order_relaxed);
}
extern "C" SMTG_EXPORT_SYMBOL void adiFixtureReadTransport(double* output) {
    for (std::size_t i = 0; i < g_transport.size(); ++i)
        output[i] = g_transport[i].load(std::memory_order_relaxed);
}

#if defined(__APPLE__)
// A macOS VST3 is a BUNDLE, and a host opens it through CFBundle rather than
// by dlopen'ing a file. The format requires these two beside the factory:
// `bundleEntry` is called once after the bundle is loaded and `bundleExit`
// once before it is unloaded, and a bundle missing them is rejected before
// `GetPluginFactory` is ever reached.
//
// There is nothing for either to do here. The fixture's state is a static
// factory and three stateless class IDs; the SDK's own reference
// implementation uses these hooks to retain the CFBundleRef so a plug-in can
// find its resources, and this one has none. They exist because the loader
// looks for them.
//
// The CMake comment that guarded this file with `if(WIN32)` said a macOS
// bundle "needs an Info.plist and bundle entry points nobody here can test".
// The Info.plist is `Info.plist.in` beside this file; these are the entry
// points; and the test is `adi_play --list`, which now discovers all three
// variants out of the built bundle on macOS.
extern "C" SMTG_EXPORT_SYMBOL bool bundleEntry(CFBundleRef) { return true; }
extern "C" SMTG_EXPORT_SYMBOL bool bundleExit() { return true; }
#elif defined(__linux__)
// Linux's pair, with the same nothing to do: the format names them, and the
// argument is the handle dlopen returned.
extern "C" SMTG_EXPORT_SYMBOL bool ModuleEntry(void*) { return true; }
extern "C" SMTG_EXPORT_SYMBOL bool ModuleExit() { return true; }
#endif

// Each row contains bus, sample offset, channel, controller, LSB, and MSB.
extern "C" SMTG_EXPORT_SYMBOL int adiFixtureReadLegacyMidi(int* output, int rows) {
    const int count = g_legacyMidiCount.load(std::memory_order_relaxed);
    const int available = std::min({rows, count, static_cast<int>(g_legacyMidi.size())});
    for (int i = 0; i < available; ++i) {
        for (const auto& field : g_legacyMidi[static_cast<std::size_t>(i)])
            *output++ = field.load(std::memory_order_relaxed);
    }
    return count;
}
// Each row is a note ID, its MIDI channel, and 1 for on or 0 for off.
extern "C" SMTG_EXPORT_SYMBOL int adiFixtureReadNoteWire(int* output, int rows) {
    const int count = g_noteWireCount.load(std::memory_order_relaxed);
    const int available = std::min({rows, count, static_cast<int>(g_noteWire.size())});
    for (int i = 0; i < available; ++i) {
        for (const auto& field : g_noteWire[static_cast<std::size_t>(i)])
            *output++ = field.load(std::memory_order_relaxed);
    }
    return count;
}
extern "C" SMTG_EXPORT_SYMBOL void adiFixtureXY(int enabled) { g_xyFixture.store(enabled != 0); }
extern "C" SMTG_EXPORT_SYMBOL double adiFixtureProcessorMix() { return g_processorMix.load(); }
extern "C" SMTG_EXPORT_SYMBOL double adiFixtureProcessorDrive() { return g_processorDrive.load(); }
extern "C" SMTG_EXPORT_SYMBOL void adiFixtureRenameDrive(int renamed) {
    g_driveRenamed.store(renamed != 0, std::memory_order_relaxed);
    if (g_lastHandler != nullptr) g_lastHandler->restartComponent(kParamTitlesChanged);
}
extern "C" SMTG_EXPORT_SYMBOL double adiFixtureMappedMemberBend() {
    return g_mappedMemberBend.load(std::memory_order_relaxed);
}
extern "C" SMTG_EXPORT_SYMBOL double adiFixtureKeyFirst() { return g_keyFirst.load(); }
extern "C" SMTG_EXPORT_SYMBOL double adiFixtureKeyLast() { return g_keyLast.load(); }
extern "C" SMTG_EXPORT_SYMBOL int adiFixtureKeyChannels() { return g_keyChannels.load(); }

extern "C" SMTG_EXPORT_SYMBOL int adiFixtureMainInPlace() { return g_mainInPlace.load(); }
extern "C" SMTG_EXPORT_SYMBOL int adiFixtureAuxiliaryBuffersValid() { return g_auxiliaryBuffersValid.load(); }
extern "C" SMTG_EXPORT_SYMBOL int adiFixtureAuxiliarySinkSilent() { return g_auxiliarySinkSilent.load(); }
