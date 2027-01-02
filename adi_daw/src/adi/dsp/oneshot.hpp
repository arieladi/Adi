// SPDX-License-Identifier: GPL-3.0-or-later
// Original ADI sampler recovered from arieladi/Adi#206, with #207's independent
// parameter modulation. Its values and DSP laws remain unverified against Live.
#pragma once
#include "adi/engine/publisher.hpp"
#include "juce/device_model.hpp"
#include <algorithm>
#include <filesystem>
#include <limits>
#include <span>
#include <vector>
namespace adi::device {
class OneShot final : public DeviceInstance {
  public:
    // Opaque immutable preparation. Construction/copying/analysis happens only
    // in prepareSample(), never when the audio thread adopts a sample slot.
    class PreparedSample {
        friend class OneShot;
        PreparedSample() = default;
        std::vector<float> data;
        int channels = 1;
        double rate = 48000;
        std::vector<std::size_t> transients, manual, zeros;
        std::size_t frames() const noexcept {
            return data.size() / static_cast<std::size_t>(channels);
        }
      public:
        ~PreparedSample() = default;
        PreparedSample(const PreparedSample&) = delete;
        PreparedSample& operator=(const PreparedSample&) = delete;
    };
    enum Param {
        Mode,
        Start,
        End,
        Length,
        LoopOn,
        LoopLength,
        Fade,
        Snap,
        Voices,
        Retrigger,
        Gate,
        SliceBy,
        Regions,
        BeatDivision,
        SlicePlayback,
        SampleBpm,
        Gain,
        Volume,
        Transpose,
        Detune,
        Attack,
        Decay,
        Sustain,
        Release,
        FadeIn,
        FadeOut,
        FilterOn,
        FilterType,
        Slope,
        Cutoff,
        Resonance,
        LfoOn,
        LfoShape,
        LfoRate,
        LfoSync,
        LfoBeat,
        LfoPitch,
        LfoVolume,
        LfoPan,
        LfoFilter,
        VelToVol,
        Count
    };
    OneShot();
    const DeviceIdentity &identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    engine::EventFlow eventFlow() const noexcept override { return engine::EventFlow::Consume; }
    void prepare(double, std::int32_t) override;
    void process(const engine::NodeIo &) noexcept override;
    /// Audio thread, before process(): the gain the NEXT note-on in this
    /// call's events takes, latched for its voice (DF-E37 e). Gains queue in
    /// order, one per note-on; a note-on with none queued plays at 1. The
    /// Sampler sends each zone's crossfade weight this way, so Vel > Vol acts
    /// on the played velocity only.
    bool queueNoteGain(double gain) noexcept;
    /// Message thread, during prepare()/configure(): ensure the per-note gain
    /// FIFO can match the caller's block event capacity without audio-thread allocation.
    void reserveNoteGains(std::size_t count);
    // Audio thread. The caller owns sample for the whole call; no ownership is
    // retained. Use a single publication source per instance until prepare().
    // A changed nonzero generation resets voices. Null or generation zero
    // clears them and plays silence. Empty replacements still need a new seq.
    void processPrepared(const engine::NodeIo&, const PreparedSample*,
                         std::uint64_t generation) noexcept;
    void resetVoices() noexcept {
        voices_ = {};
        noteGainHead_ = noteGainCount_ = 0;
    }
    /// Audio thread: whether any voice sounds. A OneShot with none, given no
    /// note-on, plays exact silence (each voice's filter is its own: no tail).
    [[nodiscard]] bool sounding() const noexcept {
        for (const auto &v : voices_)
            if (v.active)
                return true;
        return false;
    }
    /// The next prepare() starts fresh (DF-E37 f).
    void release() override { prepared_ = false; }
    void pumpMainThread() override;
    std::int32_t paramCount() const noexcept override { return Count; }
    const ParamDescriptor *paramAt(std::int32_t) const noexcept override;
    ParamValue getParam(const std::string &) const noexcept override;
    bool setParam(const std::string &, const ParamValue &) override;
    /// Any thread (an atomic store): parameter index i to a normalized value,
    /// canonical as setParam stores it, without a string lookup (DEV-21).
    void setParamAt(int i, double normalized) noexcept;
    /// The same, from a value in the parameter's own unit.
    void setRealAt(int i, double value) noexcept;
    std::string paramText(const std::string &, double) const override;
    device::ParameterTextValue paramValueFromText(const std::string &, const std::string &) const override;
    std::vector<std::string> stateRoles() const override { return {"component"}; }
    std::vector<std::uint8_t> saveState(const std::string &) const override;
    bool loadState(const std::string &, const std::vector<std::uint8_t> &) override;
    // Message thread. Copies/validates/analyses before the immutable publication.
    bool publishSample(std::span<const float> interleaved, int channels, double rate,
                       std::span<const std::size_t> manualSlices = {});
    [[nodiscard]] static std::shared_ptr<const PreparedSample> prepareSample(
        std::span<const float> interleaved, int channels, double rate,
        std::span<const std::size_t> manualSlices = {});
    // Sampler (DEV-21): set only before this voice engine is published by
    // Sampler. Classic mode pitches each key against it; Slice ignores it.
    void setRootKey(int key) noexcept { rootKey_ = std::clamp(key, 0, 127); }
    bool loadSample(const std::filesystem::path &, std::string &error);

    // Sampler gives each layer the same channel state at the start of a block,
    // including controls played before the layer had a sample.
    struct MidiChannel {
        double bend = 0;
        double modulation = 1; // Keep the authored depth until CC1 arrives.
        bool sustain = false;
        bool mcmDefined = false;
        std::uint16_t mcmMembers = 0;     // configured by MPE MCM (RPN 0,6)
        std::uint16_t sustainMembers = 0; // active MPE member mask from tagged CC64
        std::uint16_t modMembers = 0;     // active MPE member mask from tagged CC1
        std::uint16_t bendMembers = 0;    // active MPE member mask from tagged Pitch Bend
        std::uint8_t rpnMsb = 0x7f;
        std::uint8_t rpnLsb = 0x7f;
    };
    using MidiChannels = std::array<MidiChannel, 16>;
    static void rememberMidiControl(MidiChannels &, const engine::Event &) noexcept;
    void setMidiChannels(const MidiChannels &channels) noexcept { midiChannels_ = channels; }
    /// Configure MPE master-channel control routing. When `allowed` is false (Plain route),
    /// master controls stay local. Under Auto (`explicitMaster < 0`), only MPE-tagged or
    /// MCM-configured master channels apply to their zone's member channels.
    void setMpeZone(bool allowed, int explicitMaster, std::uint16_t explicitMembers) noexcept {
        mpeAllowed_ = allowed;
        explicitMpeMaster_ = (explicitMaster >= 0 && explicitMaster < 16) ? explicitMaster : -1;
        explicitMpeMembers_ = explicitMpeMaster_ >= 0
            ? static_cast<std::uint16_t>(explicitMembers & ~(1u << explicitMpeMaster_))
            : std::uint16_t{0};
    }

  private:
    using Sample = PreparedSample;
    struct Publication : engine::Sequenced {
        std::shared_ptr<const Sample> sample;
    };
    struct Filter {
        double a = 0, b = 0;
        double run(double x, double g, double r, double d, int type) noexcept;
    };
    struct Voice {
        bool active = false, held = false, sustained = false;
        std::uint64_t id = 0, age = 0;
        int key = 60, stage = 0;
        std::uint8_t channel = 0;
        double position = 0, begin = 0, end = 0, loop = 0, env = 0, releaseStep = 0, velocity = 1,
               phase = 0, random = 0, tuning = 0, gain = 1;
        std::uint32_t rng = 1;
        std::uint64_t played = 0;
        // The last pitch's read increment (exp2 is per pitch, not per sample).
        double pitchSeen = std::numeric_limits<double>::quiet_NaN(), increment = 0;
        Filter filters[2][2];
    };
    /// Gains for the next note-ons, in order (a zone weight from the Sampler).
    std::vector<double> noteGains_;
    std::size_t noteGainHead_ = 0, noteGainCount_ = 0;
    void event(const engine::Event &, const Sample *, std::array<double, Count> &) noexcept;
    static bool slice(int key, const Sample &s, const std::array<double, Count> &p, double &begin,
                      double &end) noexcept;
    void noteOn(const engine::Event &, const Sample &, const std::array<double, Count> &) noexcept;
    void releaseVoice(Voice &, const std::array<double, Count> &) noexcept;
    [[nodiscard]] std::uint16_t effectiveMasterMask(std::size_t ch, std::uint16_t perControl) const noexcept {
        if (!mpeAllowed_ || (ch != 0 && ch != 15)) return 0;
        const auto &zone = midiChannels_[ch];
        if (zone.mcmDefined) return zone.mcmMembers;
        auto mask = perControl;
        if (mask == 0 && static_cast<int>(ch) == explicitMpeMaster_) mask = explicitMpeMembers_;
        const std::size_t opposite = ch == 0 ? 15 : 0;
        const auto occupied = midiChannels_[opposite].mcmMembers;
        if (occupied != 0)
            mask = static_cast<std::uint16_t>(mask & ~(occupied | (1u << opposite)));
        return mask;
    }
    [[nodiscard]] std::uint16_t effectiveAnyMasterMembers(std::size_t ch) const noexcept {
        if (!mpeAllowed_ || ch >= 16) return 0;
        const auto &c = midiChannels_[ch];
        const auto active = static_cast<std::uint16_t>(c.sustainMembers | c.modMembers | c.bendMembers);
        return effectiveMasterMask(ch, active);
    }
    [[nodiscard]] int mpeMasterForMask(std::uint8_t channel,
                                       std::uint16_t MidiChannel::*field) const noexcept {
        if (!mpeAllowed_ || channel >= 16) return -1;
        const auto bit = static_cast<std::uint16_t>(1u << channel);
        for (const int master : {0, 15})
            if (master != static_cast<int>(channel) &&
                (effectiveMasterMask(static_cast<std::size_t>(master),
                                     midiChannels_[static_cast<std::size_t>(master)].*field) & bit) != 0)
                return master;
        return -1;
    }
    [[nodiscard]] bool channelSustained(std::uint8_t channel) const noexcept {
        if (channel >= 16) return false;
        if (midiChannels_[channel].sustain) return true;
        const int master = mpeMasterForMask(channel, &MidiChannel::sustainMembers);
        return master >= 0 && midiChannels_[static_cast<std::size_t>(master)].sustain;
    }
    double read(const Sample &, double, int) const noexcept;
    void readBoth(const Sample &, double position, double *x) const noexcept;
    void processSample(const engine::NodeIo&, const Sample*, std::uint64_t,
                       bool borrowed) noexcept;
    std::array<ParamDescriptor, Count> params_;
    std::array<std::atomic<double>, Count> values_{};
    std::array<Voice, 32> voices_{};
    MidiChannels midiChannels_{};
    std::array<double, Count> modulation_{};
    engine::SnapshotPublisher<Publication> publisher_;
    std::shared_ptr<const Sample> sample_; // message thread only, including saveState
    std::uint64_t sampleSeq_ = 0, age_ = 0;
    int rootKey_ = 60;
    bool mpeAllowed_ = true;
    int explicitMpeMaster_ = -1;
    std::uint16_t explicitMpeMembers_ = 0;
    bool borrowed_ = false;
    double rate_ = 48000;
    std::int32_t frames_ = 0;
    bool prepared_ = false;
    DeviceIdentity identity_{"internal", "adi.oneshot", "OneShot", "ADI", "1"};
};
} // namespace adi::device
