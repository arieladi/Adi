// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/engine/graph.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace adi::engine {
struct MpeOut;
}

namespace adi::device {
// ADR-0188 d3. Bar and beat are one-based. The tick field is the absolute
// musical tick modulo the ticks per quarter, independent of the meter.
struct PdTransport {
    bool playing = false;
    double bpm = 120.0;
    int timeSigNumerator = 4;
    int timeSigDenominator = 4;
    double bar = 1.0;
    double beat = 1.0;
    double ticksInQuarter = 0.0;
};

// ADR-0203 d4: a shipped canvas can use the same native core as its compiled
// Pd external, without introducing a second 64-sample scheduler. Construction
// and prepare are off-thread; every other method is serialized on the audio
// thread. The host still owns parameter declarations, MIDI routing and samples.
class NativePdDevice {
  public:
    virtual ~NativePdDevice() = default;
    virtual void prepare(double sampleRate, int maxFrames) = 0;
    virtual void process(const engine::NodeIo&, const PdTransport* fallback = nullptr) noexcept = 0;
    virtual bool sendParameter(int id, float value) noexcept = 0;
    [[nodiscard]] virtual int latencySamples() const noexcept = 0;
    [[nodiscard]] virtual bool usesTransportPosition() const noexcept { return false; }
    // A native instrument may consume the host's original note stream instead
    // of crossing the Pd MIDI 1 wire and reconstructing note identities.
    [[nodiscard]] virtual bool usesTypedMidi() const noexcept { return false; }
    virtual void resetTypedMidi() noexcept {}
    virtual void tempo(double) noexcept {}
    virtual void midi(const engine::MpeOut&) noexcept {}
    // SC-483. The message thread's calls, beside the audio thread: what a
    // native keeps besides its parameters and its samples, one stream per role
    // (the Sampler's zone table). The host lists each role with its own, saves
    // it with the project and loads it back; a refused load changes nothing.
    [[nodiscard]] virtual std::span<const std::string_view> stateRoles() const noexcept { return {}; }
    [[nodiscard]] virtual std::vector<std::uint8_t> saveState(std::string_view) const { return {}; }
    virtual bool loadState(std::string_view, std::span<const std::uint8_t>) { return false; }
    /// Message thread: the project no longer holds this role (an Undo removed
    /// its row); the native returns it to what a fresh device holds.
    virtual bool resetState(std::string_view) { return false; }
    /// Message thread, on the host's timer: frees what the audio thread has left.
    virtual void pumpMainThread() {}
};

// A synced core's position for one segment (the devices queue's item 6): its
// quarter notes, playing and BPM, and the segment's timeline sample and the
// driver's transport revision, which together tell a locate (even to the same
// position, where the quarter notes cannot) from a continuation. A core that
// has syncAtSample(quarterNotes, playing, sample, revision) is handed all four;
// one with only sync(quarterNotes, playing) the first two, as before. So
// ADI-Shaper takes the sample and revision as soon as its core has the call,
// with no change here.
template <class Core>
void syncPosition(Core& core, const engine::DeviceTransport& position,
                  const engine::TransportInfo* transport) noexcept {
    core.tempo(position.bpm);
    if constexpr (requires { core.syncAtSample(0.0, true, std::int64_t{}, std::uint64_t{}); }) {
        core.syncAtSample(position.quarterNotes, position.playing, position.sample,
                          transport != nullptr ? transport->transportRevision : 0);
    } else {
        core.sync(position.quarterNotes, position.playing);
    }
}

// Compiled-in canvas bytes (only CRLF/LF may differ), not a filename or an
// external's name. Any other edit or unsupported I/O stays on the Pd path.
/// DEV-21: the Sampler hosted as a built-in instrument, from its declaration
/// text (adi/sampler_declarations.hpp); null when the text does not parse.
[[nodiscard]] std::unique_ptr<NativePdDevice> makeSamplerNative(std::string_view declarations);
[[nodiscard]] std::unique_ptr<NativePdDevice> makeNativePdDevice(
    std::string_view patchText, int inChannels, int outChannels);

// The host verifies the resolved abstractions too: a user-edited adi.param or
// adi.transport must retain its Pd behaviour instead of being substituted.
[[nodiscard]] bool nativePdAbstractionMatches(std::string_view filename,
                                             std::string_view text) noexcept;
} // namespace adi::device
