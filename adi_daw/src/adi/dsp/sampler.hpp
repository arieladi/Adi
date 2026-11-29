// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "oneshot.hpp"
namespace adi::device {
class Sampler final : public DeviceInstance {
  public:
    /// A key, velocity or sample-select range. In memory the fades are WIDTHS
    /// (the bank mode's saved form, kept from before SC-483): the first
    /// fadeLow steps above low rise from silence, the last fadeHigh below high
    /// fall to it. The slot table's state stream writes them as Live and
    /// PLAN DEV-02 do, as POSITIONS (low, high, where the rise ends, where the
    /// fall begins), whole numbers 0..127; saveSlotZones and loadSlotZones
    /// turn one into the other exactly.
    struct Range {
        double low = 0, high = 127, fadeLow = 0, fadeHigh = 0;
    };
    struct Zone {
        Range key{}, velocity{}, select{};
        int root = 60, channels = 1;
        double sampleRate = 48000, start = 0, end = 1, loopStart = 0, crossfade = 0;
        double gainDb = 0, pan = 0, detune = 0;
        /// The bank mode's zone-fade law. In slot mode the law is the
        /// instrument's, parameter 52 (Live has one switch for all zones), and
        /// this field is neither read nor saved.
        bool loop = false, constantPower = true;
        /// SC-483, Live's Scale of a sample: the percent of a semitone each
        /// key away from the root moves the pitch (100, as every sample before).
        double scale = 100;
        // SC-483, Live's Sustain Mode and Release Mode. All are fractions of
        // the whole sample, as start, end and loopStart are.
        double loopEnd = -1;       ///< where the sustain loop ends; below 0, at the zone's end
        bool pingPong = false;     ///< the sustain loop runs forward and back
        /// After note-off, when the sustain loop is on: 0 stay in it, 1 play
        /// on to the end, 2 play on and loop from releaseLoop to the end,
        /// 3 that loop forward and back.
        int release = 0;
        double releaseLoop = 0;    ///< where the release loop starts
        double releaseFade = 0;    ///< its crossfade, as crossfade is the sustain loop's
        /// Live's Detune of each loop, in cents (-50 to 50): the pitch a voice
        /// plays at inside the sustain loop, and inside the release loop.
        double loopDetune = 0, releaseDetune = 0;
        std::vector<float> samples;
        // A layer's name (SC-483, row 23) is the stream field "name", written
        // by the layer list (src/adi/sampler_layers.hpp). It is not sound, so
        // it is not a field here: the table keeps it as it keeps any field it
        // does not read, and writes it back on save.
    };
    Sampler();
    // DEV-21, the Sampler as a built-in instrument: SLOT MODE. 32 fixed layers,
    // layer i playing the host's sample slot i+1, borrowed for each call. A
    // filled slot is a zone over every key and velocity until publishSlotZones
    // gives it another shape; filling one slot never cuts another's voices.
    static constexpr std::size_t kSlots = 32;
    /// Minimum layer capacity, also covering legacy Pd MIDI-sized blocks.
    static constexpr std::size_t kEventCapacity = 512;
    struct SlotSample {
        const OneShot::PreparedSample *sample = nullptr;
        std::uint64_t generation = 0;
    };
    struct SlotBacked {};
    static constexpr SlotBacked slotBacked{};
    explicit Sampler(SlotBacked);
    /// Audio thread (slot mode). Each slot's sample is owned by the caller for
    /// the call; a changed generation resets that slot's voices only.
    void processSlots(const engine::NodeIo &, std::span<const SlotSample, kSlots>) noexcept;
    /// Message thread (slot mode): the 32 zone shapes, whole, without samples.
    /// Refused, keeping the old table, if any zone is invalid or holds samples.
    bool publishSlotZones(std::span<const Zone, kSlots>);
    /// Message thread (slot mode), SC-483: the table last published.
    [[nodiscard]] const std::array<Zone, kSlots> &slotZones() const noexcept { return slotTable_; }
    /// Message thread (slot mode), SC-483: the zone table as a state stream of
    /// its own, beside the parameters and the samples. Only the slots that
    /// differ from a fresh zone are listed, so a Sampler nobody shaped saves an
    /// empty list. Loading takes a missing field as a fresh zone's and refuses
    /// the whole table, keeping the old one, if any zone is invalid.
    [[nodiscard]] std::vector<std::uint8_t> saveSlotZones() const;
    bool loadSlotZones(std::span<const std::uint8_t>);
    /// Message thread (slot mode): every slot a fresh zone again, nothing kept
    /// from a newer build: what a Sampler whose project holds no zone table has.
    bool resetSlotZones();
    /// Audio thread: every voice of every layer stops (a MIDI reset).
    void resetVoices() noexcept;
    /// Any thread: parameter index to a normalized value, no string lookup.
    bool setParamAt(std::size_t index, double normalized) noexcept;
    const DeviceIdentity &identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    engine::EventFlow eventFlow() const noexcept override { return engine::EventFlow::Consume; }
    void prepare(double, std::int32_t) override;
    // The next prepare() re-prepares even at the same format (voices reset).
    void release() override { prepared_ = false; }
    void process(const engine::NodeIo &) noexcept override;
    void pumpMainThread() override {
        publisher_.collect();
        slotZones_.collect();
    }
    bool publishZones(std::span<const Zone>);
    std::int32_t paramCount() const noexcept override {
        return static_cast<std::int32_t>(params_.size());
    }
    const ParamDescriptor *paramAt(std::int32_t) const noexcept override;
    ParamValue getParam(const std::string &) const noexcept override;
    bool setParam(const std::string &, const ParamValue &) override;
    std::vector<std::string> stateRoles() const override { return {"component"}; }
    std::vector<std::uint8_t> saveState(const std::string &) const override;
    bool loadState(const std::string &, const std::vector<std::uint8_t> &) override;

  private:
    struct Layer {
        Zone zone;
        std::unique_ptr<OneShot> engine;
    };
    struct Bank : engine::Sequenced {
        std::vector<Layer> layers;
    };
    static bool valid(const Zone &) noexcept;
    /// A zone's Scale is accepted from -200 % to 200 %: Live's range is a
    /// reading still owed, and accepting more than it never refuses a saved zone.
    static constexpr double kScaleLimit = 200;
    /// The slot table's ranges are whole numbers (PLAN DEV-02's 4-byte form).
    static bool whole(const Zone &) noexcept;
    static double real(const ParamDescriptor &, double normalized) noexcept;
    static double weight(const Range &, double, bool) noexcept;
    void configure(Layer &);
    struct SlotZones : engine::Sequenced {
        std::array<Zone, kSlots> zones{};
    };
    void initialise();
    static void applyZone(OneShot &, const Zone &) noexcept;
    // The Sampler's own parameters, after the 23 it hands to every layer.
    static constexpr std::size_t kSelect = 23, kReverse = 24, kLoopFadePower = 25, kRoundRobin = 26,
                                 kRoundRobinMode = 27, kInterpolation = 28, kSnap = 29, kDetune = 30,
                                 kSpread = 31, kZoneShift = 32;
    /// SC-483: the pitch envelope's nine parameters (on, amount, attack,
    /// decay, sustain, release, initial, peak, end) are 34 to 42, the filter
    /// envelope's 43 to 51 (kPitchEnvelope and kFilterEnvelope, below).
    /// SC-483: the zone fades' law for every slot (Live's one switch), after
    /// the envelopes: on, constant power, as each zone's was by default.
    static constexpr std::size_t kZoneFadePower = 51;
    /// SC-483, Live's Round Robin reset (row 19): the grid the cycle restarts
    /// on, item by item of parameter 53, in quarter notes (0 Off; then 1/16,
    /// 1/8, 1/4, 1/2 of a whole note; then 1, 2 and 4 bars, given as
    /// negative bar counts). The items are ADI's; Live's list is a reading owed.
    static constexpr std::size_t kRoundRobinReset = 52;
    static constexpr std::array<double, 8> kRobinResetQuarters{0, .25, .5, 1, 2, -1, -2, -4};
    /// SC-483, Live's A, D and R Slope: three parameters each for the pitch
    /// envelope (54 to 56) and the filter envelope (57 to 59), -100..100 %,
    /// 0 (the straight segments every envelope had before) by default.
    static constexpr std::size_t kPitchSlopes = 53, kFilterSlopes = 56;
    /// SC-483, Live's Aux envelope (rows 90, 91), parameters 60 to 74: on (60),
    /// attack, decay, sustain, release, initial, peak, end (61 to 67), the
    /// three slopes (68 to 70), then destination A and its amount (71, 72)
    /// and destination B and its amount (73, 74). Off by default.
    static constexpr std::size_t kAuxOn = 59, kAuxTimes = 60, kAuxSlopes = 67, kAuxRoutes = 70;
    /// SC-483, Live's envelope Loop modes (OneShot::EnvelopeLoop): three
    /// parameters each, as OneShot's amp envelope has them (SC-482): the mode
    /// (None by default, the envelope as before), the time back to the initial
    /// level (ms) and the Beat and Sync modes' Repeat (quarter notes): the pitch
    /// envelope's 75 to 77, the filter envelope's 78 to 80, the Aux envelope's
    /// 81 to 83.
    static constexpr std::size_t kPitchLoop = 74, kFilterLoop = 77, kAuxLoop = 80;
    /// SC-483, Live's Shaper (rows 87, 88): on (84), its curve (85: Soft,
    /// Hard, Sine, 4-bit, OneShot::Shape), its amount (86, 0..100 %) and
    /// after the filter (87; off: before it). Off by default.
    static constexpr std::size_t kShaper = 83;
    /// Where one envelope's parameters are: its switch, its amount (none for
    /// the Aux envelope, whose amounts are its destinations'), the first of its
    /// seven times and levels, the first of its three slopes, the first of its
    /// three loop parameters.
    static constexpr std::size_t kNoParam = std::numeric_limits<std::size_t>::max();
    struct EnvelopeParams {
        std::size_t on, amount, times, slopes, loop;
    };
    static constexpr EnvelopeParams kPitchEnvelope{33, 34, 35, kPitchSlopes, kPitchLoop},
        kFilterEnvelope{42, 43, 44, kFilterSlopes, kFilterLoop},
        kAuxEnvelope{kAuxOn, kNoParam, kAuxTimes, kAuxSlopes, kAuxLoop};
    /// Room for every parameter the Sampler has (87) and will have; a block's
    /// values are an array of this size, on the stack.
    static constexpr std::size_t kParamCapacity = 128;
    using Values = std::array<double, kParamCapacity>;
    /// Parameter i's value in its own unit, this block (its value and modulation).
    double realAt(const Values &initial, std::size_t i) const noexcept;
    OneShot::Envelope envelopeAt(const Values &initial, const EnvelopeParams &) const noexcept;
    /// The law the zone fades of layer z follow in this block: the
    /// instrument's switch in slot mode, the zone's own in the bank mode.
    bool zonePower(const Values &initial, const Zone &z) const noexcept;
    /// SC-483, Spread: at 100 % the two voices of a note play this many cents
    /// below and above it. ADI's law; Live's is a reading still owed.
    static constexpr double kSpreadCents = 25;
    /// The parameters a state of the first version held (SC-483 added to them).
    static constexpr std::size_t kFirstParams = 24;
    void playLayer(const engine::NodeIo &, OneShot &, const Zone &,
                   const Values &initial,
                   const OneShot::PreparedSample *, std::uint64_t generation, bool slot,
                   std::size_t layer) noexcept;
    /// SC-483, Round Robin: with it on, the one layer that plays each note-on
    /// of this call, among the layers the note matches (a null zone is a layer
    /// that cannot play). Audio thread.
    void chooseLayers(const engine::NodeIo &, const Values &initial,
                      std::span<const Zone *const, kSlots>) noexcept;
    static constexpr std::int8_t kNoLayer = -1;
    std::vector<std::int8_t> chosen_;   // per note-on of the call, in order
    bool roundRobin_ = false;           // this call's
    std::uint32_t robinCount_ = 0, robinSeed_ = 1;
    std::int8_t robinLast_ = kNoLayer;
    /// SC-483, Round Robin reset: the grid step of the last note-on while the
    /// song played (kNoStep when stopped, so starting the song restarts the cycle).
    static constexpr std::int64_t kNoStep = std::numeric_limits<std::int64_t>::min();
    std::int64_t robinStep_ = kNoStep;
    /// The step of the reset grid (in quarters; a negative grid counts bars)
    /// that a note `frames` after the block's start falls in.
    std::int64_t robinStep(const engine::TransportInfo &, double grid, std::int32_t frames) const noexcept;
    void rememberEvents(engine::EventSpan) noexcept;
    std::array<std::unique_ptr<OneShot>, kSlots> slotEngines_{};
    engine::SnapshotPublisher<SlotZones> slotZones_;
    std::array<Zone, kSlots> slotTable_{};         // message thread: what slotZones_ holds
    /// Message thread: what each slot's saved object held that this build does
    /// not know (a newer build's fields), as CBOR of an object, and the same for
    /// the table's own object. Written back under the known fields on save, so
    /// a project opened and saved here keeps them.
    std::array<std::vector<std::uint8_t>, kSlots> slotUnknown_{};
    std::vector<std::uint8_t> tableUnknown_;
    std::uint64_t slotZonesSeen_ = 0;              // audio thread
    std::array<std::uint64_t, kSlots> slotSeen_{}; // audio thread
    bool slotMode_ = false;
    void publish(std::unique_ptr<Bank>);
    std::vector<ParamDescriptor> params_;
    std::vector<std::uint32_t> destinations_;
    std::array<std::atomic<double>, kParamCapacity> values_{};
    Values modulation_{};
    OneShot::MidiChannels midiChannels_{};
    engine::SnapshotPublisher<Bank> publisher_;
    Bank *messageBank_ = nullptr; // publisher owns it; message thread only
    std::vector<engine::Event> events_;
    std::vector<float> scratch_;
    double rate_ = 48000;
    int maxFrames_ = 4096;
    bool prepared_ = false;
    DeviceIdentity identity_{"internal", "adi.sampler", "Sampler", "ADI", "1"};
};
} // namespace adi::device
