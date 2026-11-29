// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/audio/warp_map.hpp"
#include <array>
#include <cstddef>
#include <vector>

namespace adi::device {
// Opaque immutable preparation. Construction/copying/analysis happens only
// in prepareSample(), never when the audio thread adopts a sample slot.
class PreparedSample {
  public:
    /// SC-482: Sensitivity's steps, 0 % to 100 % in 5 % steps.
    static constexpr int kSensitivitySteps = 21;
  private:
    friend class OneShot;
    PreparedSample() = default;
    std::vector<float> data;
    int channels = 1;
    double rate = 48000;
    std::vector<std::size_t> manual, zeros;
    std::vector<WarpMarker> warpMarkers;
    double warpStart = 0;
    double warpCoordinate(double frame, bool virtualFrame) const noexcept;
    /// SC-482: the transient slices at each step of Sensitivity; step 10
    /// (50 %, the default) is the one list OneShot found before
    /// Sensitivity existed, found the same way.
    std::array<std::vector<std::size_t>, kSensitivitySteps> transients;
    std::size_t frames() const noexcept {
        return data.size() / static_cast<std::size_t>(channels);
    }
  public:
    ~PreparedSample() = default;
    PreparedSample(const PreparedSample&) = delete;
    PreparedSample& operator=(const PreparedSample&) = delete;
};
// Common sample playback data. Key, velocity, and sample-select ranges, note
// triggering, and slice selection are the instruments' mappings.
struct SampleZone {
    struct Tone {
        int root = 60;
        double detune = 0, gainDb = 0, pan = 0;
    };
    // Loop coordinates are fractions of the whole sample. A negative sustain
    // end means the end of the selected region.
    struct Loops {
        double loopEnd = -1;
        bool pingPong = false;
        // Note-off behavior: keep the sustain loop, continue to the end,
        // loop the release forward, or loop it forward and back.
        int release = 0;
        double releaseLoop = 0, releaseFade = 0;
        double loopDetune = 0, releaseDetune = 0;
    };
    // Authored settings used by the Sampler's bank and slot state adapters.
    struct Settings : Tone, Loops {
        double start = 0, end = 1, loopStart = 0, crossfade = 0;
        bool loop = false;
        double scale = 100;
    };

    // Borrowed for one render call. The publication still owns the sample.
    const PreparedSample* sample = nullptr;
    Tone tone;
    Loops loops;
    // The region parameters retain their original units so multiplication
    // and division at the frame boundary occur in the original order.
    double startPercent = 0, endPercent = 100;
    double loopLengthPercent = 100, crossfadePercent = 0;
    bool looping = false, linearFade = false;
};
} // namespace adi::device
