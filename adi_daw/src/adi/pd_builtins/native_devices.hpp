// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/engine/graph.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string_view>

namespace adi::engine {
struct MpeOut;
}

namespace adi::dsp { struct MultibandMonitor; }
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

// One independent value per bar. Only the owner thread takes a shared pointer.
struct VocoderMeters {
    static_assert(std::atomic<float>::is_always_lock_free);
    std::array<std::atomic<float>, 40> power{};
};

// ADR-0203 d4: a shipped canvas can use the same native core as its compiled
// Pd external, without introducing a second 64-sample scheduler. Construction
// and prepare are off-thread; every other method is serialized on the audio
// thread. The host still owns parameter declarations, MIDI routing and samples.
class NativePdDevice {
  public:
    virtual ~NativePdDevice() = default;
    virtual std::shared_ptr<const VocoderMeters> vocoderMeters() const noexcept { return {}; }
    virtual std::shared_ptr<dsp::MultibandMonitor> multibandMonitor() const noexcept { return {}; }
    virtual void prepare(double sampleRate, int maxFrames) = 0;
    virtual void process(const engine::NodeIo&, const PdTransport* fallback = nullptr) noexcept = 0;
    virtual bool sendParameter(int id, float value) noexcept = 0;
    [[nodiscard]] virtual int latencySamples() const noexcept = 0;
    [[nodiscard]] virtual bool usesTransportPosition() const noexcept { return false; }
    // A native instrument may consume the host's original note stream instead
    // of crossing the Pd MIDI 1 wire and reconstructing note identities.
    [[nodiscard]] virtual bool usesTypedMidi() const noexcept { return false; }
    virtual void resetTypedMidi() noexcept {}
    virtual void setTypedMidiMpeZone(bool, int, std::uint16_t) noexcept {}
    virtual void tempo(double) noexcept {}
    virtual void midi(const engine::MpeOut&) noexcept {}
    virtual void resetMidi() noexcept {}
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
