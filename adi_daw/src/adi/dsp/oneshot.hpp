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
    /// on the played velocity only. `reverse` (SC-483) plays that note from
    /// its end to its start. `cents` and `pan` (-1 left .. 1 right) are that
    /// voice's own, for the Sampler's Spread; a `partner` is the second voice
    /// of such a pair and does not retrigger the first.
    void queueNoteGain(double gain, bool reverse = false, double cents = 0, double pan = 0,
                       bool partner = false) noexcept;
    /// SC-483, Live's Sampler envelopes (pitch, filter): from `initial` to
    /// `peak` over the attack, to `sustain` over the decay, held, and from
    /// wherever it is at note-off to `end` over the release. Levels 0..1,
    /// times in ms. It moves its destination by `amount` semitones at level 1;
    /// off, or at amount 0, it moves nothing. Each segment's slope (-1..1,
    /// Live's A, D and R Slope) bends it: 0 is the straight line, bit for bit;
    /// above 0 it moves fast first and slow at its end, below 0 the other way
    /// (kSlopeCurve says how far).
    /// SC-483, Live's envelope Loop modes, in Live's order and with the laws
    /// OneShot's amp envelope has (SC-482), so the Sampler's and OneShot's
    /// choosers do the same. None: as above. Trigger: note-off is ignored, the
    /// release follows the decay. Loop: at the end of the decay of a held note,
    /// back to `initial` over `loopTime` ms (a straight segment), then the
    /// attack again. Beat: a held note does the same at every `repeat` quarter
    /// notes counted from its note-on, wherever the envelope is. Sync: as Beat,
    /// on the song's grid of `repeat` (Beat while the song is stopped). Live's
    /// manual puts Sync's first repeat on the nearest sixteenth note instead:
    /// a reading owed, for both devices.
    enum class EnvelopeLoop { None, Trigger, Loop, Beat, Sync, Count };
    struct Envelope {
        bool on = false;
        double amount = 0, attack = 0, decay = 600, sustain = 0, release = 50, initial = 0, peak = 1, end = 0;
        double attackSlope = 0, decaySlope = 0, releaseSlope = 0;
        EnvelopeLoop loop = EnvelopeLoop::None;
        double loopTime = 100, repeat = 1;  ///< ms (Loop); quarter notes (Beat, Sync)
        [[nodiscard]] bool heard() const noexcept { return on && amount != 0; }
    };
    /// SC-483: a segment at slope s goes (1 - exp(-k s t)) / (1 - exp(-k s))
    /// of its way at fraction t of its time, k this. Halfway through its time
    /// it has gone 92.4 % of its way at s = 1 and 7.6 % at s = -1 (a slope and
    /// its opposite are the same curve turned round). ADI's law; Live's curve
    /// is a reading owed.
    static constexpr double kSlopeCurve = 5;
    /// The fraction of its way a segment at `slope` has gone at fraction `t`
    /// of its time (exactly t at slope 0).
    [[nodiscard]] static double sloped(double t, double slope) noexcept;
    /// SC-483, where Live's Aux envelope can go in a voice. ADI's laws, at
    /// amount a (-1..1) and envelope level L (0..1): Pitch moves the pitch
    /// 48 a L semitones and Cutoff the cutoff 6 a L octaves (the ranges of the
    /// pitch and filter envelopes' amounts); Volume scales the level by
    /// 1 - a (1 - L) above 0 and by 1 + a L below (at 100 % the level is L,
    /// at -100 % it is 1 - L); Pan moves the pan a L (-1 left .. 1 right).
    /// Live has 29 destinations; the others need the modulation to reach
    /// their parameters per voice, and are not built.
    enum class AuxTo { Off, Pitch, Cutoff, Volume, Pan, Count };
    static constexpr double kAuxPitch = 48, kAuxOctaves = 6;
    /// SC-483, Live's Sampler Shaper curves. ADI's laws on x times the drive
    /// g: Soft tanh(g x); Hard g x clipped to -1..1; Sine sin(g x pi/2), which
    /// folds back above 1; FourBit g x clipped and rounded to the nearest 1/8
    /// (17 levels, silence one of them). Live's curves are a reading owed.
    enum class Shape { Off, Soft, Hard, Sine, FourBit, Count };
    /// The drive at the Shaper's amount 100 % (amount a gives 1 + 15 a, up to
    /// 24 dB). ADI's law.
    static constexpr double kShaperDrive = 16;
    [[nodiscard]] static double shaped(Shape, double x, double drive) noexcept;
    /// SC-483, for the Sampler's layers: how a voice travels its sample beyond
    /// OneShot's own controls. Positions are fractions of the whole sample. A
    /// fresh Travel is OneShot's own behaviour, bit for bit.
    struct Travel {
        double loopEnd = -1;    ///< where the sustain loop ends; below 0, at the region's end
        bool pingPong = false;  ///< the sustain loop runs forward and back
        /// After note-off: 0 stay in the sustain loop, 1 play on to the end,
        /// 2 play on and loop from releaseLoop to the end, 3 that loop forward and back.
        int release = 0;
        double releaseLoop = 0; ///< where the release loop starts
        double releaseFade = 0; ///< its crossfade, 0..1 of half its length, as Fade is the sustain loop's
        bool linearFade = false; ///< loop crossfades are linear instead of constant-power
        /// Live's loop Detune: cents a voice plays at while it is inside the
        /// sustain loop, and inside the release loop after note-off.
        double loopCents = 0, releaseCents = 0;
        /// The instrument's Detune, in cents, for every voice.
        double cents = 0;
        /// Live's Scale of a Sampler zone, as a fraction: the semitones a key
        /// one away from the root moves the pitch (1: every key a semitone).
        double keyScale = 1;
        /// How a transposed sample is read between its frames: 0 the nearest
        /// frame below, 1 a straight line (OneShot's own), 2 a four-point cubic.
        int interpolation = 1;
        /// The pitch envelope moves the voice's pitch, the filter envelope
        /// its cutoff, each by its amount in semitones.
        Envelope pitch{}, filter{};
        /// The Aux envelope (its amount unused: heard when on) and its two
        /// destinations, each an AuxTo and an amount -1..1.
        Envelope aux{};
        std::array<int, 2> auxTo{};
        std::array<double, 2> auxBy{};
        /// Live's Sampler Shaper (Filter/Global): its curve (Shape: Off, the
        /// voice as before), its drive (the factor the signal is multiplied by
        /// before the curve, 1 and up) and whether it comes after the filter.
        Shape shaper = Shape::Off;
        double shaperDrive = 1;
        bool shaperAfterFilter = false;
        [[nodiscard]] bool auxReaches(AuxTo to) const noexcept {
            if (!aux.on)
                return false;
            for (std::size_t route = 0; route < 2; ++route)
                if (auxTo[route] == static_cast<int>(to) && auxBy[route] != 0)
                    return true;
            return false;
        }
    };
    /// Audio thread, before process() (as setRootKey).
    void setTravel(const Travel &travel) noexcept { travel_ = travel; }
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
    };
    using MidiChannels = std::array<MidiChannel, 16>;
    static void rememberMidiControl(MidiChannels &, const engine::Event &) noexcept;
    void setMidiChannels(const MidiChannels &channels) noexcept { midiChannels_ = channels; }

  private:
    using Sample = PreparedSample;
    struct Publication : engine::Sequenced {
        std::shared_ptr<const Sample> sample;
    };
    struct Filter {
        double a = 0, b = 0;
        double run(double x, double g, double r, double d, int type) noexcept;
    };
    /// SC-483: where a voice's Envelope is: its stage (0 attack, 1 decay,
    /// 2 sustain, 3 release, 4 at its end, 5 Loop's way back to the initial
    /// level), how far through it, and the level the stage started from.
    /// Beat and Sync: `beat`, this sample's place in quarter notes (from the
    /// note-on, or in the song), and `next`, the repeat it waits for (NaN until
    /// its first sample).
    struct EnvelopeState {
        int stage = 0;
        double phase = 0, from = 0, level = 0;
        double beat = 0, next = std::numeric_limits<double>::quiet_NaN();
        /// This sample's level, then a step on; `released` starts the release.
        /// `quarterStep`: the quarter notes a sample lasts.
        double advance(const Envelope &, bool released, double rate, double quarterStep) noexcept;
    };
    /// Audio thread: an envelope's state at a note-on `frame` of this block.
    void startEnvelope(EnvelopeState &, const Envelope &, int frame) const noexcept;
    /// Audio thread, this block's (processSample sets them): the quarter notes
    /// a sample lasts, and the song's place at the block's start in quarter
    /// notes (NaN while it is stopped).
    double quarterStep_ = 2. / 48000, songQuarters_ = std::numeric_limits<double>::quiet_NaN();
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
        // SC-483: the sustain loop's end, the release loop's start, and for a
        // reversed voice the frame that position 0 reads (position p reads
        // mirror - p). backward: a forward-and-back loop on its way back.
        // tail: released, and out of the sustain loop for the rest of the sample.
        double loopEnd = 0, releaseLoop = 0, mirror = 0;
        bool backward = false, tail = false, reversed = false;
        double spreadCents = 0, pan = 0;  // SC-483: a Spread voice's own, from its ticket
        EnvelopeState pitchEnvelope{}, filterEnvelope{}, auxEnvelope{};  // SC-483
        Filter filters[2][2];
    };
    /// What the next note-ons take, in order (a zone weight from the Sampler).
    struct NoteTicket {
        double gain = 1;
        bool reverse = false;
        double cents = 0, pan = 0;
        bool partner = false;
    };
    std::array<NoteTicket, 256> noteGains_{};
    std::size_t noteGainHead_ = 0, noteGainCount_ = 0;
    Travel travel_{};
    void event(const engine::Event &, const Sample *, std::array<double, Count> &) noexcept;
    static bool slice(int key, const Sample &s, const std::array<double, Count> &p, double &begin,
                      double &end) noexcept;
    void noteOn(const engine::Event &, const Sample &, const std::array<double, Count> &) noexcept;
    void releaseVoice(Voice &, const std::array<double, Count> &) noexcept;
    double read(const Sample &, double, int, int quality = 1) const noexcept;
    void readBoth(const Sample &, double position, double *x, int quality = 1) const noexcept;
    /// SC-483: a four-point cubic (Catmull-Rom) between frames a and a + 1.
    static double cubic(const Sample &, std::size_t a, std::size_t channel, double t) noexcept;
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
    bool borrowed_ = false;
    double rate_ = 48000;
    std::int32_t frames_ = 0;
    bool prepared_ = false;
    DeviceIdentity identity_{"internal", "adi.oneshot", "OneShot", "ADI", "1"};
};
} // namespace adi::device
