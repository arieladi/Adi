// SPDX-License-Identifier: GPL-3.0-or-later
#include "oneshot.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/blob.hpp"
#include "adi/controller_data.hpp"
#include "adi/engine/mpe_input.hpp"
#include "adi/engine/transport.hpp"
#include "adi/textproj.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <nlohmann/json.hpp>
#include <numbers>
namespace adi::device {
namespace {
constexpr double pi = std::numbers::pi;
struct Spec {
    const char *id;
    const char *name;
    const char *unit;
    double lo, hi, def;
    int steps;
};
constexpr Spec specs[]{{"mode", "Mode", "", 0, 2, 0, 3},
                       {"start", "Start", "%", 0, 100, 0, 0},
                       {"end", "End", "%", 0, 100, 100, 0},
                       {"length", "Length", "%", .01, 100, 100, 0},
                       {"loop_on", "Loop", "", 0, 1, 1, 2},
                       {"loop_length", "Loop length", "%", .01, 100, 100, 0},
                       {"fade", "Loop fade", "%", 0, 100, 0, 0},
                       {"snap", "Snap", "", 0, 1, 1, 2},
                       {"voices", "Voices", "", 1, 32, 6, 32},
                       {"retrigger", "Retrigger", "", 0, 1, 1, 2},
                       {"gate", "Gate (off: Trigger)", "", 0, 1, 0, 2},
                       {"slice_by", "Slice by", "", 0, 3, 0, 4},
                       {"regions", "Regions", "", 1, 64, 8, 64},
                       {"beat_division", "Slice beat division", "quarter notes", .0625, 16, 1, 0},
                       {"slice_playback", "Slice playback", "", 0, 2, 0, 3},
                       {"sample_bpm", "Sample tempo", "BPM", 20, 999, 120, 0},
                       {"gain", "Sample gain", "dB", -48, 24, 0, 0},
                       {"volume", "Volume", "dB", -36, 36, -12, 0},
                       {"transpose", "Transpose", "st", -48, 48, 0, 97},
                       {"detune", "Detune", "cents", -50, 50, 0, 0},
                       {"attack", "Attack", "ms", .1, 20000, .1, 0},
                       {"decay", "Decay", "ms", 1, 60000, 600, 0},
                       {"sustain", "Sustain", "dB", -70, 0, 0, 0},
                       {"release", "Release", "ms", 1, 60000, 50, 0},
                       {"fade_in", "Fade in", "ms", 0, 2000, .1, 0},
                       {"fade_out", "Fade out", "ms", 0, 2000, .1, 0},
                       {"filter_on", "Filter", "", 0, 1, 1, 2},
                       {"filter_type", "Filter type", "", 0, 3, 0, 4},
                       {"slope", "24 dB (off: 12 dB)", "", 0, 1, 1, 2},
                       {"cutoff", "Frequency", "Hz", 30, 22000, 22000, 0},
                       {"resonance", "Resonance", "%", 0, 125, 0, 0},
                       {"lfo_on", "LFO", "", 0, 1, 1, 2},
                       {"lfo_shape", "LFO shape", "", 0, 5, 0, 6},
                       {"lfo_rate", "LFO rate", "Hz", .01, 30, 1, 0},
                       {"lfo_sync", "LFO sync", "", 0, 1, 0, 2},
                       {"lfo_beat", "LFO period", "quarter notes", .0625, 32, 1, 0},
                       {"lfo_pitch", "LFO pitch", "st", 0, 24, 0, 0},
                       {"lfo_volume", "LFO volume", "%", 0, 100, 0, 0},
                       {"lfo_pan", "LFO pan", "%", 0, 100, 0, 0},
                       {"lfo_filter", "LFO filter", "octaves", 0, 8, 0, 0},
                       {"vel_to_vol", "Vel > Vol", "%", 0, 100, 35, 0},
                       // SC-482. Times take the amp envelope's ranges and
                       // defaults; Sustain is a level (Live shows these two
                       // envelopes' Sustain as a level, not in dB). The amounts
                       // are Live's Fe < Env (+-72 st) and Pe < Env (+-48 st)
                       // as the parity list names them; the defaults of the
                       // times and sustains are a reading still to take, and
                       // play nothing while the amount is 0 or Pitch env off.
                       {"fe_attack", "Filter env attack", "ms", .1, 20000, .1, 0},
                       {"fe_decay", "Filter env decay", "ms", 1, 60000, 600, 0},
                       {"fe_sustain", "Filter env sustain", "%", 0, 100, 0, 0},
                       {"fe_release", "Filter env release", "ms", 1, 60000, 50, 0},
                       {"fe_amount", "Filter env amount", "st", -72, 72, 0, 0},
                       {"pe_on", "Pitch env", "", 0, 1, 0, 2},
                       {"pe_attack", "Pitch env attack", "ms", .1, 20000, .1, 0},
                       {"pe_decay", "Pitch env decay", "ms", 1, 60000, 600, 0},
                       {"pe_sustain", "Pitch env sustain", "%", 0, 100, 0, 0},
                       {"pe_release", "Pitch env release", "ms", 1, 60000, 50, 0},
                       {"pe_amount", "Pitch env amount", "st", -48, 48, 0, 0},
                       // SC-482: Live's two circuit choosers, Drive (0..24 dB,
                       // for every circuit but Clean, on low-, high- and
                       // band-pass), and the cutoff's velocity and key amounts.
                       {"filter_circuit", "Filter circuit (LP/HP)", "", 0, 4, 0, 5},
                       {"filter_circuit_bp", "Filter circuit (BP/Notch)", "", 0, 1, 0, 2},
                       {"drive", "Filter drive", "dB", 0, 24, 0, 0},
                       {"filter_vel", "Filter < Vel", "%", 0, 100, 0, 0},
                       {"filter_key", "Filter < Key", "%", 0, 100, 0, 0},
                       // SC-482: the LFO's Attack (its depth fades in), its
                       // Retrigger (on: each note starts it at Offset, as
                       // every note did before; off: it joins the free-running
                       // LFO), Offset in degrees, and its rate's key amount.
                       // The Attack range is a reading still to take.
                       {"lfo_attack", "LFO attack", "ms", 0, 10000, 0, 0},
                       {"lfo_retrigger", "LFO retrigger", "", 0, 1, 1, 2},
                       {"lfo_offset", "LFO offset", "deg", 0, 360, 0, 0},
                       {"lfo_key", "LFO < Key", "%", 0, 100, 0, 0},
                       // SC-482: Glide (mono, legato: a note played over a
                       // held one slides the same voice to it) and Portamento
                       // (polyphonic: each new note slides from the last
                       // one's pitch), both only from a note still sounding.
                       // Off is what OneShot did. The Time range is a reading.
                       {"glide_mode", "Glide", "", 0, 2, 0, 3},
                       {"glide_time", "Glide time", "ms", 0, 5000, 50, 0},
                       // SC-482: Pan as Live shows it (50 L .. 50 R) and Pan <
                       // Rnd, a random pan drawn for each note; both add to the
                       // LFO's pan under its law (centre 1 and 1, hard left
                       // sqrt 2 and 0).
                       {"pan", "Pan", "", -50, 50, 0, 0},
                       {"pan_random", "Pan < Rnd", "%", 0, 100, 0, 0},
                       // SC-482: Spread plays each note as two voices, one
                       // detuned up and panned left, one down and right, both
                       // by the amount (0, the default, is one voice as before).
                       {"spread", "Spread", "%", 0, 100, 0, 0},
                       // SC-482: Slice by Transient's Sensitivity: more slices
                       // as it rises (up to 64). 50 % finds the slices OneShot
                       // found before it existed; Live's default is a reading.
                       {"slice_sensitivity", "Sensitivity", "%", 0, 100, 50, 0},
                       // SC-482: Live's Morph filter. On, it takes Filter
                       // type's place: Morph sweeps low-pass (0 %), band-pass
                       // (25 %), high-pass (50 %), notch (75 %) and back to
                       // low-pass (100 %), each stop that type exactly, with
                       // the band-pass/notch circuit chooser. Off, as before.
                       // Live's crossfade law and range are a reading.
                       {"filter_morph_on", "Morph filter", "", 0, 1, 0, 2},
                       {"filter_morph", "Morph", "%", 0, 100, 0, 0},
                       // SC-482: the amp envelope's Loop chooser (Classic).
                       // Trigger plays attack and decay and then releases,
                       // whatever note-off does; Loop, at the end of the decay
                       // of a held note, returns to 0 over Loop time and starts
                       // again; Beat restarts the same way every Repeat (in
                       // quarter notes) from note-on, Sync on the song's grid of
                       // Repeat. The ranges, defaults and the chooser's order
                       // are readings still to take.
                       {"amp_loop", "Amp env loop", "", 0, 4, 0, 5},
                       {"amp_loop_time", "Amp env loop time", "ms", .1, 20000, 100, 0},
                       {"amp_repeat", "Amp env repeat", "quarter notes", .0625, 16, 1, 0},
                       // SC-482: Simpler's choice of loop crossfade curve (its
                       // context menu): constant power, the default and what
                       // OneShot always played, or linear.
                       {"loop_fade_power", "Constant-power loop fade", "", 0, 1, 1, 2},
                       // SC-482: Classic's Start inside the flagged region (Live
                       // has the flags and, within them, Start and Length): the
                       // note starts this far into the region and Length
                       // counts from there, ending at the End flag at most.
                       {"region_start", "Start in region", "%", 0, 100, 0, 0},
                       // SC-482: the filter and pitch envelopes' Loop choosers,
                       // the amp envelope's laws on their own levels (their
                       // initial value is 0, as at note-on); in every mode, as
                       // the two envelopes run in every mode.
                       {"fe_loop", "Filter env loop", "", 0, 4, 0, 5},
                       {"fe_loop_time", "Filter env loop time", "ms", .1, 20000, 100, 0},
                       {"fe_repeat", "Filter env repeat", "quarter notes", .0625, 16, 1, 0},
                       {"pe_loop", "Pitch env loop", "", 0, 4, 0, 5},
                       {"pe_loop_time", "Pitch env loop time", "ms", .1, 20000, 100, 0},
                       {"pe_repeat", "Pitch env repeat", "quarter notes", .0625, 16, 1, 0},
                       {"warp_mode", "Warp mode", "", 0, 1, 0, 2},
                       {"warp_beats", "Warp as (0 = Sample tempo)", "quarter notes", 0, 256, 0, 0},
                       {"warp_duration", "Warp duration", "", 0, 2, 1, 3}};
// SC-482: Spread at 100 % detunes its two voices this far apart in cents, half
// up and half down, and pans them hard left and right (ADI's span and law:
// Live's are a reading still to take). Each voice plays at half the level, so
// the two sum to the one voice they come from as the amount goes to 0.
constexpr double kSpreadCents = 50;
// SC-482: Filter < Vel at 100 % opens the cutoff this far at full velocity
// (ADI's span: Live's is a reading still to take); a softer note, less.
constexpr double kFilterVelocityOctaves = 4;
static_assert(std::size(specs) == OneShot::Count);
double real(int i, double n) {
    const auto &s = specs[i];
    const double v = s.lo + std::clamp(n, 0., 1.) * (s.hi - s.lo);
    return s.steps ? std::round(v) : v;
}
double normal(int i, double v) {
    return std::clamp((v - specs[i].lo) / (specs[i].hi - specs[i].lo), 0., 1.);
}
// SC-482: the transient list Sensitivity (percent) picks: 50 % is step 10.
std::size_t sensitivityStep(double percent) noexcept {
    constexpr long last = OneShot::PreparedSample::kSensitivitySteps - 1;
    return static_cast<std::size_t>(
        std::clamp(std::lround(percent / 100. * static_cast<double>(last)), 0L, last));
}
} // namespace
OneShot::OneShot() {
    for (int i = 0; i < Count; ++i) {
        const auto &s = specs[i];
        auto &p = params_[static_cast<std::size_t>(i)];
        p.id = s.id;
        p.name = s.name;
        p.unit = s.unit;
        p.domain = s.steps ? ParamDomain::Enum : ParamDomain::Real;
        p.minReal = s.lo;
        p.maxReal = s.hi;
        p.hasRealRange = true;
        p.defaultValue = ParamValue::withReal(normal(i, s.def), s.def);
        p.shape = s.steps == 2 ? ParamShape::Switch
                  : s.steps    ? ParamShape::Menu
                               : ParamShape::Continuous;
        p.stepCount = s.steps;
        values_[static_cast<std::size_t>(i)].store(p.defaultValue.normalized);
    }
}
const ParamDescriptor *OneShot::paramAt(std::int32_t i) const noexcept {
    return i >= 0 && i < Count ? &params_[static_cast<std::size_t>(i)] : nullptr;
}
ParamValue OneShot::getParam(const std::string &id) const noexcept {
    for (int i = 0; i < Count; ++i)
        if (params_[static_cast<std::size_t>(i)].id == id) {
            const auto n = values_[static_cast<std::size_t>(i)].load(std::memory_order_relaxed);
            return ParamValue::withReal(n, real(i, n));
        }
    return {};
}
bool OneShot::setParam(const std::string &id, const ParamValue &v) {
    if (!std::isfinite(v.normalized))
        return false;
    for (int i = 0; i < Count; ++i)
        if (params_[static_cast<std::size_t>(i)].id == id) {
            values_[static_cast<std::size_t>(i)].store(normal(i, real(i, v.normalized)),
                                                       std::memory_order_relaxed);
            return true;
        }
    return false;
}
void OneShot::setParamAt(int i, double n) noexcept {
    if (i < 0 || i >= Count || !std::isfinite(n)) {
        return;
    }
    values_[static_cast<std::size_t>(i)].store(normal(i, real(i, n)), std::memory_order_relaxed);
}
void OneShot::setRealAt(int i, double value) noexcept {
    if (i < 0 || i >= Count || !std::isfinite(value)) {
        return;
    }
    setParamAt(i, normal(i, value));
}
std::string OneShot::paramText(const std::string &id, double n) const {
    if (!std::isfinite(n))
        return {};
    for (int i = 0; i < Count; ++i)
        if (params_[static_cast<std::size_t>(i)].id == id) {
            const auto value = real(i, n);
            const auto k = static_cast<std::size_t>(std::max(0., value));
            if (i == Mode)
                return std::array{"Classic", "1-Shot", "Slice"}[k];
            if (i == SliceBy)
                return std::array{"Region", "Beat", "Transient", "Manual"}[k];
            if (i == SlicePlayback)
                return std::array{"Mono", "Poly", "Thru"}[k];
            if (i == FilterType)
                return std::array{"Low-pass", "High-pass", "Band-pass", "Notch"}[k];
            if (i == LfoShape)
                return std::array{"Sine", "Square", "Triangle", "Saw down", "Saw up", "Random"}[k];
            if (i == FilterCircuit)
                return std::array{"Clean", "OSR", "MS2", "SMP", "PRD"}[k];
            if (i == FilterCircuitBp)
                return std::array{"Clean", "OSR"}[k];
            if (i == GlideMode)
                return std::array{"Off", "Glide", "Portamento"}[k];
            if (i == AmpLoopMode || i == FilterEnvLoopMode || i == PitchEnvLoopMode)
                return std::array{"None", "Trigger", "Loop", "Beat", "Sync"}[k];
            if (i == WarpMode)
                return std::array{"Off", "Re-Pitch"}[k];
            if (i == WarpBeats && value == 0)
                return "Sample tempo";
            if (i == WarpDuration)
                return std::array{"Half", "Normal", "Double"}[k];
            if (specs[i].steps == 2)
                return value > 0 ? "On" : "Off";
            return std::to_string(value) + " " + specs[i].unit;
        }
    return {};
}
void OneShot::prepare(double rate, std::int32_t frames) {
    const double accepted = std::isfinite(rate) && rate >= 1000 && rate <= 768000 ? rate : 48000;
    // DF-E37 (f), ADR-0090 d5: an unchanged rate and block size changes
    // nothing, so a graph rebuild does not cut sounding notes. release()
    // makes the next prepare() a fresh start.
    if (prepared_ && accepted == rate_ && frames == frames_)
        return;
    prepared_ = true;
    frames_ = frames;
    rate_ = accepted;
    voices_ = {};
    midiChannels_ = {};
    age_ = 0;
    lfoClock_ = 0;
    panRng_ = 1;
    sampleSeq_ = 0;
    borrowed_ = false;
    modulation_.fill(0);
}
void OneShot::pumpMainThread() { publisher_.collect(); }
std::shared_ptr<const OneShot::PreparedSample> OneShot::prepareSample(
    std::span<const float> audio, int channels, double rate,
    std::span<const std::size_t> manual, std::span<const std::size_t> transientOverrides,
    std::span<const WarpMarker> warpMarkers, std::int64_t warpStart) {
    if (channels < 1 || channels > 2 || !std::isfinite(rate) || rate < 1000 || rate > 768000 ||
        audio.empty() || audio.size() > 16 * 1024 * 1024 ||
        audio.size() % static_cast<std::size_t>(channels) || manual.size() > 64 ||
        transientOverrides.size() > 63)
        return {};
    for (float x : audio)
        if (!std::isfinite(x))
            return {};
    auto s = std::shared_ptr<Sample>(new Sample);
    s->data.assign(audio.begin(), audio.end());
    s->channels = channels;
    s->rate = rate;
    if (!warpMarkers.empty()) {
        if (warpMarkers.size() < 2 || warpStart < 0 || warpMarkers.front() != WarpMarker{} ||
            warpMarkers.back().sourceFrame <= 0 || warpMarkers.back().tick <= 0 ||
            static_cast<std::uint64_t>(warpStart) > s->frames() ||
            static_cast<std::uint64_t>(warpMarkers.back().sourceFrame) > s->frames() - static_cast<std::uint64_t>(warpStart))
            return {};
        for (std::size_t marker = 1; marker < warpMarkers.size(); ++marker)
            if (warpMarkers[marker].sourceFrame <= warpMarkers[marker - 1].sourceFrame ||
                warpMarkers[marker].tick <= warpMarkers[marker - 1].tick)
                return {};
        if (warpMarkers.size() > 2) {
            s->warpMarkers.assign(warpMarkers.begin(), warpMarkers.end());
            s->warpStart = static_cast<double>(warpStart);
        }
    }
    s->manual = {0};
    for (auto m : manual) {
        if (m >= s->frames())
            return {};
        s->manual.push_back(m);
    }
    std::sort(s->manual.begin(), s->manual.end());
    s->manual.erase(std::unique(s->manual.begin(), s->manual.end()), s->manual.end());
    if (s->manual.size() > 64)
        return {};
    std::vector<std::size_t> authored(transientOverrides.begin(), transientOverrides.end());
    std::sort(authored.begin(), authored.end());
    authored.erase(std::unique(authored.begin(), authored.end()), authored.end());
    std::erase(authored, std::size_t{0});
    if (!authored.empty() && authored.back() >= s->frames())
        return {};
    // SC-482: one detector a Sensitivity step, all in one pass over the same
    // envelope. Step k's threshold is the old law's (level above 0.05 and
    // above 3 x the envelope, 10 ms after the last slice) times
    // 2^((10 - k) / 5): step 10 is that law exactly (x 1), step 0 four times
    // as strict, step 20 a quarter. The scale is ADI's, Live's a reading.
    constexpr int steps = Sample::kSensitivitySteps;
    std::array<double, steps> strictness{};
    std::array<std::size_t, steps> last{};
    for (int k = 0; k < steps; ++k) {
        strictness[static_cast<std::size_t>(k)] = std::exp2((10 - k) / 5.);
        s->transients[static_cast<std::size_t>(k)] = {0};
    }
    const double loosest = strictness[static_cast<std::size_t>(steps - 1)];
    s->zeros = {0};
    double envelope = 0;
    for (std::size_t i = 1; i < s->frames(); ++i) {
        const auto ch = static_cast<std::size_t>(channels);
        const float x = s->data[i * ch], prev = s->data[(i - 1) * ch];
        if ((x >= 0 && prev < 0) || (x < 0 && prev >= 0))
            s->zeros.push_back(i);
        const double level = std::abs(x);
        if (level > std::max(.05 * loosest, envelope * 3 * loosest))
            for (std::size_t k = 0; k < static_cast<std::size_t>(steps); ++k) {
                auto &found = s->transients[k];
                if (found.size() < 64 && level > std::max(.05 * strictness[k], envelope * 3 * strictness[k]) &&
                    i - last[k] > static_cast<std::size_t>(rate * .01)) {
                    found.push_back(i);
                    last[k] = i;
                }
            }
        envelope = .995 * envelope + .005 * level;
        if (envelope < 1e-30) {
            envelope = 0;
        }
    }
    if (!authored.empty()) {
        // Each Sensitivity changes the detected points only. Keep every
        // authored marker at the cap and count a coincident detector once.
        const auto detectedLimit = 64 - authored.size();
        for (auto& detected : s->transients) {
            std::erase_if(detected, [&](std::size_t frame) {
                return std::binary_search(authored.begin(), authored.end(), frame);
            });
            detected.resize(std::min(detected.size(), detectedLimit));
            detected.insert(detected.end(), authored.begin(), authored.end());
            std::sort(detected.begin(), detected.end());
        }
    }
    return s;
}
std::vector<std::size_t> OneShot::transientSlices(const PreparedSample &s, double sensitivity) {
    return s.transients[sensitivityStep(std::isfinite(sensitivity) ? sensitivity : 50.)];
}
double PreparedSample::warpCoordinate(double frame, bool virtualFrame) const noexcept {
    if (warpMarkers.empty()) return frame;
    const auto& lastMarker = warpMarkers.back();
    const double relative = frame - warpStart, span = static_cast<double>(lastMarker.sourceFrame);
    if (relative <= 0 || relative >= span) return frame;
    // The two ends use the same coordinates as the sample. Between them
    // the virtual position advances uniformly in ticks, including at loops.
    const double ticksPerFrame = static_cast<double>(lastMarker.tick) / span;
    const auto input = [virtualFrame](const WarpMarker& marker) {
        return static_cast<double>(virtualFrame ? marker.sourceFrame : marker.tick);
    };
    const auto output = [virtualFrame](const WarpMarker& marker) {
        return static_cast<double>(virtualFrame ? marker.tick : marker.sourceFrame);
    };
    const double at = virtualFrame ? relative : relative * ticksPerFrame;
    // Debug MSVC vector iterators use a shared proxy lock. This search runs
    // for each rendered frame, so borrow the immutable marker array directly.
    const auto* first = warpMarkers.data();
    const auto* last = first + warpMarkers.size();
    const auto* after = std::upper_bound(first, last, at,
        [&](double point, const WarpMarker& marker) { return point < input(marker); });
    if (after == last) return warpStart + span;
    const auto before = after - 1;
    const double mapped = output(*before) + (at - input(*before)) *
        (output(*after) - output(*before)) / (input(*after) - input(*before));
    return warpStart + (virtualFrame ? mapped / ticksPerFrame : mapped);
}
bool OneShot::publishSample(std::span<const float> audio, int channels, double rate,
                            std::span<const std::size_t> manual) {
    auto s = prepareSample(audio, channels, rate, manual);
    if (!s) return false;
    auto publication = std::make_unique<Publication>();
    publication->sample = s;
    sample_ = std::move(s);
    publisher_.publish(std::move(publication));
    publisher_.collect();
    return true;
}
bool OneShot::loadSample(const std::filesystem::path &path, std::string &error) {
    try {
        audio::WavReader w(path);
        if (w.channels() < 1 || w.channels() > 2 || w.frames() > 16 * 1024 * 1024 / w.channels())
            throw std::runtime_error("OneShot needs mono/stereo audio up to 64 MiB decoded");
        std::vector<float> data(static_cast<std::size_t>(w.frames()) * w.channels());
        if (w.read(data.data(), static_cast<std::uint32_t>(w.frames())) != w.frames())
            throw std::runtime_error("incomplete sample");
        if (!publishSample(data, w.channels(), w.sampleRate()))
            throw std::runtime_error("invalid sample");
        error.clear();
        return true;
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
}
std::vector<std::uint8_t> OneShot::saveState(const std::string &role) const {
    if (role != "component")
        return {};
    nlohmann::json j = {{"version", 1}, {"params", nlohmann::json::array()}};
    for (const auto &v : values_)
        j["params"].push_back(v.load(std::memory_order_relaxed));
    if (sample_) {
        std::vector<std::uint8_t> bytes;
        bytes.reserve(sample_->data.size() * 4);
        for (float f : sample_->data) {
            const auto u = std::bit_cast<std::uint32_t>(f);
            for (unsigned k = 0; k < 4; ++k)
                bytes.push_back(static_cast<std::uint8_t>(u >> (k * 8)));
        }
        j["audio"] = nlohmann::json::binary(bytes);
        j["channels"] = sample_->channels;
        j["rate"] = sample_->rate;
        j["slices"] = sample_->manual;
    }
    return nlohmann::json::to_cbor(j);
}
bool OneShot::loadState(const std::string &role, const std::vector<std::uint8_t> &bytes) {
    if (role != "component" || bytes.size() > 70 * 1024 * 1024)
        return false;
    try {
        const auto j = nlohmann::json::from_cbor(bytes);
        // SC-482: a state saved before a control existed holds fewer values
        // (41 before SC-482); each missing one takes its default, which plays
        // what that state played. More than this build knows is refused.
        const auto saved = j.at("params").size();
        if (j.at("version") != 1 || saved < static_cast<std::size_t>(kLegacyCount) ||
            saved > static_cast<std::size_t>(Count))
            return false;
        std::array<double, Count> values{};
        for (int i = 0; i < Count; ++i) {
            auto &v = values[static_cast<std::size_t>(i)];
            if (static_cast<std::size_t>(i) >= saved) {
                v = params_[static_cast<std::size_t>(i)].defaultValue.normalized;
                continue;
            }
            v = j.at("params").at(static_cast<std::size_t>(i)).get<double>();
            if (!std::isfinite(v) || v < 0 || v > 1)
                return false;
        }
        if (j.contains("audio")) {
            const auto &data = j.at("audio").get_binary();
            if (data.size() % 4)
                return false;
            std::vector<float> audio(data.size() / 4);
            for (std::size_t i = 0; i < audio.size(); ++i) {
                std::uint32_t u = 0;
                for (unsigned k = 0; k < 4; ++k)
                    u |= static_cast<std::uint32_t>(data[i * 4 + k]) << (k * 8);
                audio[i] = std::bit_cast<float>(u);
            }
            if (!publishSample(audio, j.at("channels").get<int>(), j.at("rate").get<double>(),
                               j.at("slices").get<std::vector<std::size_t>>()))
                return false;
        } else {
            auto p = std::make_unique<Publication>();
            sample_.reset();
            publisher_.publish(std::move(p));
        }
        for (int i = 0; i < Count; ++i)
            values_[static_cast<std::size_t>(i)].store(values[static_cast<std::size_t>(i)],
                                                       std::memory_order_relaxed);
        return true;
    } catch (...) {
        return false;
    }
}
double OneShot::Filter::run(double x, double g, double r, double d, int type) noexcept {
    // r = 1 / q and d = 1 + g * (g + r), the caller's once for every stage
    // and channel of a voice's sample (the same values, so the same bits).
    const double v1 = (a + g * (x - b)) / d;
    const double v2 = b + g * v1;
    a = 2 * v1 - a;
    b = 2 * v2 - b;
    if (std::abs(a) < 1e-30) {
        a = 0;
    }
    if (std::abs(b) < 1e-30) {
        b = 0;
    }
    const double high = x - r * v1 - v2;
    return type == 0 ? v2 : type == 1 ? high : type == 2 ? v1 : high + v2;
}
void OneShot::Filter::stage(double x, double g, double r, double d, int circuit, double drive,
                            double &v1, double &v2, double &high) noexcept {
    // ADI's circuits, each a saturation around Clean's stage (unit slope at
    // 0, so a quiet signal hears little of it): OSR clips its resonance (the
    // band state); MS2 soft-clips its input and its resonance; SMP shapes its
    // input asymmetrically and clips its resonance harder; PRD leaves its input
    // clean and lets the resonance overdrive. Live's own laws are readings.
    // Clean with a drive of 1 is run()'s arithmetic, bit for bit.
    x *= drive;
    if (circuit == Ms2)
        x = std::tanh(x);
    else if (circuit == Smp)
        x = x >= 0 ? std::tanh(x) : std::tanh(1.5 * x) / 1.5;
    v1 = (a + g * (x - b)) / d;
    v2 = b + g * v1;
    a = 2 * v1 - a;
    b = 2 * v2 - b;
    if (circuit == Osr || circuit == Ms2)
        a = std::tanh(a);
    else if (circuit == Smp)
        a = a / std::sqrt(1 + a * a);
    else if (circuit == Prd)
        a = 1.5 * std::tanh(a / 1.5);
    if (std::abs(a) < 1e-30) {
        a = 0;
    }
    if (std::abs(b) < 1e-30) {
        b = 0;
    }
    high = x - r * v1 - v2;
}
double OneShot::Filter::runCircuit(double x, double g, double r, double d, int type, int circuit,
                                   double drive) noexcept {
    double v1 = 0, v2 = 0, high = 0;
    stage(x, g, r, d, circuit, drive, v1, v2, high);
    return type == 0 ? v2 : type == 1 ? high : type == 2 ? v1 : high + v2;
}
double OneShot::Filter::runMorph(double x, double g, double r, double d, const double *w,
                                 int circuit, double drive) noexcept {
    double v1 = 0, v2 = 0, high = 0;
    stage(x, g, r, d, circuit, drive, v1, v2, high);
    // At a stop the weights are 1 and 0: low-pass v2, band-pass v1, high-pass
    // high, notch v2 + high (run()'s high + v2: the same sum).
    return w[0] * v2 + w[1] * v1 + w[2] * high;
}
double OneShot::sloped(double t, double slope) noexcept {
    if (slope == 0) {
        return t;
    }
    // expm1 keeps the small slopes exact; the two minus signs cancel.
    const double k = kSlopeCurve * slope;
    return std::expm1(-k * t) / std::expm1(-k);
}
double OneShot::shaped(Shape shape, double x, double drive) noexcept {
    const double y = drive * x;
    switch (shape) {
    case Shape::Soft:
        return std::tanh(y);
    case Shape::Hard:
        return std::clamp(y, -1., 1.);
    case Shape::Sine:
        return std::sin(y * pi * .5);
    case Shape::FourBit:
        return std::round(std::clamp(y, -1., 1.) * 8) / 8;
    default:
        return x;
    }
}
double OneShot::EnvelopeState::advance(const Envelope &e, bool released, double rate,
                                       double quarterStep) noexcept {
    // SC-483, Live's Loop modes (EnvelopeLoop). With None every line below
    // is the envelope as it was before them.
    const bool trigger = e.loop == EnvelopeLoop::Trigger;
    const bool held = stage < 3 || stage == 5;
    if (released && !trigger && held) {
        stage = 3;
        from = level;
        phase = 0;
    } else if (held && (e.loop == EnvelopeLoop::Beat || e.loop == EnvelopeLoop::Sync)) {
        const double repeat = std::max(1e-3, e.repeat);
        if (std::isnan(next)) {
            next = (std::floor(beat / repeat) + 1) * repeat;
        }
        if (beat >= next) {
            // A repeat: back to the initial level over the loop time, then the attack.
            next = (std::floor(beat / repeat) + 1) * repeat;
            stage = 5;
            from = level;
            phase = 0;
        }
        beat += quarterStep;
    }
    if (stage == 2) {
        if (!trigger && e.loop != EnvelopeLoop::Loop) {
            return level = e.sustain;
        }
        // Trigger: on to the release; Loop: back to the initial level.
        stage = trigger ? 3 : 5;
        from = level = e.sustain;
        phase = 0;
    }
    if (stage == 4) {
        return level = e.end;
    }
    const double target = stage == 0 ? e.peak : stage == 1 ? e.sustain : stage == 5 ? e.initial : e.end;
    const double ms = stage == 0 ? e.attack : stage == 1 ? e.decay : stage == 5 ? e.loopTime : e.release;
    const double slope = stage == 0 ? e.attackSlope : stage == 1 ? e.decaySlope : stage == 5 ? 0. : e.releaseSlope;
    level = from + (target - from) * sloped(phase, slope);
    phase += 1 / std::max(1., rate * ms * .001);
    if (phase >= 1) {
        from = target;
        phase = 0;
        stage = stage == 0 ? 1 : stage == 1 ? 2 : stage == 5 ? 0 : 4;
    }
    return level;
}
void OneShot::startEnvelope(EnvelopeState &state, const Envelope &e, int frame) const noexcept {
    state = {};
    state.level = state.from = e.initial;
    // Sync counts in the song's quarter notes from this note's frame (the
    // transport is the block's start, and an event's frame counts from it:
    // NodeIo); Beat, and Sync while the song is stopped, from the note-on.
    if (e.loop == EnvelopeLoop::Sync && !std::isnan(songQuarters_)) {
        state.beat = songQuarters_ + static_cast<double>(frame) * quarterStep_;
    }
}
double OneShot::cubic(const Sample &s, std::size_t a, std::size_t ch, double t) noexcept {
    // Catmull-Rom through the frames a - 1 .. a + 2, the edges repeated: it
    // passes through every frame and draws any quadratic exactly.
    const std::size_t last = s.frames() - 1, stride = static_cast<std::size_t>(s.channels);
    const double before = s.data[(a > 0 ? a - 1 : 0) * stride + ch], x0 = s.data[a * stride + ch],
                 x1 = s.data[std::min(a + 1, last) * stride + ch],
                 x2 = s.data[std::min(a + 2, last) * stride + ch];
    const double c1 = .5 * (x1 - before), c2 = before - 2.5 * x0 + 2 * x1 - .5 * x2,
                 c3 = .5 * (x2 - before) + 1.5 * (x0 - x1);
    return ((c3 * t + c2) * t + c1) * t + x0;
}
double OneShot::read(const Sample &s, double position, int channel, int quality) const noexcept {
    position = std::clamp(position, 0., static_cast<double>(s.frames() - 1));
    const auto a = static_cast<std::size_t>(position);
    const auto b = std::min(a + 1, s.frames() - 1);
    const auto ch = static_cast<std::size_t>(std::min(channel, s.channels - 1)),
               stride = static_cast<std::size_t>(s.channels);
    const double x = s.data[a * stride + ch];
    if (quality == 0)
        return x;
    if (quality == 2)
        return cubic(s, a, ch, position - static_cast<double>(a));
    return x + (s.data[b * stride + ch] - x) * (position - static_cast<double>(a));
}
void OneShot::readBoth(const Sample &s, double position, double *x, int quality) const noexcept {
    // read() for channels 0 and 1 at one position: the same arithmetic, the
    // position's clamp and index taken once.
    position = std::clamp(position, 0., static_cast<double>(s.frames() - 1));
    const auto a = static_cast<std::size_t>(position);
    const auto b = std::min(a + 1, s.frames() - 1);
    const auto stride = static_cast<std::size_t>(s.channels);
    const double t = position - static_cast<double>(a);
    for (int c = 0; c < 2; ++c) {
        const auto ch = static_cast<std::size_t>(std::min(c, s.channels - 1));
        const double y = s.data[a * stride + ch];
        if (quality == 0)
            x[c] = y;
        else if (quality == 2)
            x[c] = cubic(s, a, ch, t);
        else
            x[c] = y + (s.data[b * stride + ch] - y) * t;
    }
}
void OneShot::queueNoteGain(double gain, bool reverse, double cents, double pan, bool partner) noexcept {
    if (noteGainCount_ == noteGains_.size() || !std::isfinite(gain) || !std::isfinite(cents) ||
        !std::isfinite(pan))
        return;
    noteGains_[(noteGainHead_ + noteGainCount_) % noteGains_.size()] = {
        std::max(0., gain), reverse, std::clamp(cents, -100., 100.), std::clamp(pan, -1., 1.), partner};
    ++noteGainCount_;
}

double OneShot::sourceTempo(const Sample &s, const std::array<double, Count> &p) noexcept {
    if (p[WarpMode] == 0)
        return p[SampleBpm];
    double bpm = p[SampleBpm];
    if (p[WarpBeats] > 0) {
        // The same two endpoint markers as an affine clip warp. A fit
        // is expressed in quarter notes and resolved to the clip tick grid.
        const auto ticks = std::max<std::int64_t>(1, std::llround(p[WarpBeats] * textproj::kPPQ));
        const std::array<WarpMarker, 2> markers{{{}, {static_cast<std::int64_t>(s.frames()), ticks}}};
        bpm = audio::sourceTempoBpm(markers, s.rate);
    }
    // Twice the assigned beats for the same source frames means twice the
    // source BPM, so the source plays at half speed at a fixed song tempo.
    return std::ldexp(bpm, static_cast<int>(p[WarpDuration]) - 1);
}

// DF-E46: the source region a Slice-mode key plays, or false for a key with
// no slice. Every Slice By mode refuses a slice that begins at or past End
// and cuts one that runs past it, unless Slice Playback is Thru.
bool OneShot::slice(int key, const Sample &s, const std::array<double, Count> &p, double &begin,
                    double &end) noexcept {
    if (key < 0)
        return false;
    const int by = static_cast<int>(p[SliceBy]);
    double from = 0, to = end;
    if (by < 2) {
        const double size = by == 0 ? (end - begin) / p[Regions]
                                    : s.rate * 60 / sourceTempo(s, p) * p[BeatDivision];
        if (by == 1 && p[WarpMode] != 0 && !s.warpMarkers.empty()) {
            const double sliceStart = s.warpCoordinate(begin, true) + key * size;
            from = s.warpCoordinate(sliceStart, false);
            if (p[SlicePlayback] != 2)
                to = std::min(end, s.warpCoordinate(sliceStart + size, false));
        } else {
            from = begin + key * size;
            if (p[SlicePlayback] != 2)
                to = std::min(end, from + size);
        }
    } else {
        const auto &slices = by == 2 ? s.transients[sensitivityStep(p[SliceSensitivity])] : s.manual;
        auto first = std::lower_bound(slices.begin(), slices.end(), static_cast<std::size_t>(begin));
        if (static_cast<std::size_t>(slices.end() - first) <= static_cast<std::size_t>(key))
            return false;
        const auto it = first + key;
        from = static_cast<double>(*it);
        if (p[SlicePlayback] != 2 && it + 1 != slices.end())
            to = std::min(end, static_cast<double>(*(it + 1)));
    }
    if (from >= end)
        return false;
    begin = from;
    end = to;
    return true;
}
void OneShot::noteOn(const engine::Event &e, const SampleZone &zone,
                     const std::array<double, Count> &p) noexcept {
    if(e.dim>127 || e.channel>=midiChannels_.size() || !std::isfinite(e.value) || e.value<=0)return;
    const int mode = static_cast<int>(p[Mode]);
    // The region this note plays is decided BEFORE a voice is chosen (DF-E46
    // a): in Slice mode a key with no slice plays nothing and steals nothing.
    const auto &s = *zone.sample;
    const double frames = static_cast<double>(s.frames());
    double begin = std::min(frames - 1, frames * zone.startPercent / 100.);
    double end = std::max(begin + 1, frames * zone.endPercent / 100.);
    if (mode == 0 && p[RegionStart] > 0) {
        // SC-482: Start in region, then Length from there, within the flags.
        const double flagEnd = end, span = end - begin;
        begin = std::min(flagEnd - 1, begin + span * p[RegionStart] / 100.);
        end = std::min(flagEnd, begin + span * p[Length] / 100.);
    } else if (mode == 0)
        end = begin + (end - begin) * p[Length] / 100.;
    if (mode == 2 && !slice(e.dim - 36, s, p, begin, end)) {
        // The per-note gain queued for this note is its own: take it, so the
        // next note gets the one queued for it.
        if (noteGainCount_ > 0) {
            noteGainHead_ = (noteGainHead_ + 1) % noteGains_.size();
            --noteGainCount_;
        }
        return;
    }
    // SC-482: Glide and Portamento slide from the pitch the newest sounding
    // note is at (its key and what it still has to slide). A slice's pitch is
    // not its key's, so Slice mode does not glide.
    const int glide = mode == 2 ? 0 : static_cast<int>(p[GlideMode]);
    double from = std::numeric_limits<double>::quiet_NaN();
    if (glide != 0) {
        const Voice *newest = nullptr;
        for (const auto &w : voices_)
            if (w.active && (!newest || w.age > newest->age))
                newest = &w;
        if (newest)
            from = newest->key + newest->glide;
    }
    const double glideSamples = std::max(1., rate_ * p[GlideTime] * .001);
    if (glide == 1 && voices_[0].active && voices_[0].held) {
        // Glide is legato: the held voice keeps its envelopes and its place
        // in the sample, takes the new note's identity and slides to its key.
        auto &v = voices_[0];
        if (noteGainCount_ > 0) {
            noteGainHead_ = (noteGainHead_ + 1) % noteGains_.size();
            --noteGainCount_;
        }
        v.glide = from - e.dim;
        v.glideStep = v.glide / glideSamples;
        v.key = e.dim;
        v.id = e.noteId;
        v.channel = e.channel;
        v.age = ++age_;
        v.sustained = false;
        return;
    }
    const bool mono = mode == 1 || (mode == 2 && p[SlicePlayback] != 1) || glide == 1;
    const int count = mono ? 1 : static_cast<int>(p[Voices]);
    // SC-483: the second voice of a Spread pair does not retrigger the first.
    const bool partner = noteGainCount_ > 0 && noteGains_[noteGainHead_].partner;
    Voice *selected = nullptr;
    for (int i = 0; i < 32; ++i)
        if (i >= count || (p[Retrigger] > 0 && !partner && voices_[static_cast<std::size_t>(i)].key == e.dim))
            voices_[static_cast<std::size_t>(i)].active = false;
    for (int i = 0; i < count; ++i)
        if (!voices_[static_cast<std::size_t>(i)].active) {
            selected = &voices_[static_cast<std::size_t>(i)];
            break;
        }
    if (!selected)
        selected = &*std::min_element(voices_.begin(), voices_.begin() + count,
                                      [](const Voice &a, const Voice &b) { return a.age < b.age; });
    *selected = {};
    auto &v = *selected;
    v.active = true;
    v.held = true;
    v.id = e.noteId;
    v.key = e.dim;
    v.channel = e.channel;
    v.age = ++age_;
    v.velocity = std::clamp(e.value, 0., 1.);
    v.gain = 1;
    bool reverse = false;
    if (noteGainCount_ > 0) {
        v.gain = noteGains_[noteGainHead_].gain;
        reverse = noteGains_[noteGainHead_].reverse;
        v.spreadCents = noteGains_[noteGainHead_].cents;
        v.pan = noteGains_[noteGainHead_].pan;
        noteGainHead_ = (noteGainHead_ + 1) % noteGains_.size();
        --noteGainCount_;
    }
    v.rng = static_cast<std::uint32_t>(v.age) | 1u;
    // SC-482: Retrigger on starts the LFO at Offset (0 is where every note's
    // started before); off, at the free-running LFO's phase.
    v.phase = p[LfoRetrigger] > 0 ? p[LfoOffset] / 360. : lfoClock_;
    v.phase -= std::floor(v.phase);
    // SC-482: the amp envelope loop's count starts here (read only by Beat
    // and Sync; the song position is the block's moved to this note's frame).
    v.loopSong0 = songQuarters_ + static_cast<double>(e.frame) * quarterStep_;
    v.loopBeatStep = quarterStep_;
    v.loopNext = std::numeric_limits<double>::quiet_NaN();
    if (!std::isnan(from)) {
        v.glide = from - e.dim;
        v.glideStep = v.glide / glideSamples;
    }
    if (p[PanRandom] > 0) {
        panRng_ = 1664525u * panRng_ + 1013904223u;
        v.randomPan = (static_cast<double>(panRng_) / 2147483648. - 1) * p[PanRandom] / 100.;
    }
    v.begin = begin;
    v.end = end;
    v.loop = v.end - (v.end - v.begin) * zone.loopLengthPercent / 100.;
    const auto snap = [&](double x) {
        auto it = std::lower_bound(s.zeros.begin(), s.zeros.end(), static_cast<std::size_t>(x));
        if (it == s.zeros.end())
            return x;
        return static_cast<double>(*it);
    };
    if (p[Snap] > 0) {
        v.begin = snap(v.begin);
        v.loop = snap(v.loop);
        v.end = std::min(frames, snap(v.end));
    }
    v.end = std::max(v.begin + 1, v.end);
    v.loop = std::clamp(v.loop, v.begin, v.end - 1);
    // SC-483: the Sampler's own loop points. With a fresh Travel the sustain
    // loop ends where the region does, as it always did.
    v.loopEnd = v.end;
    if (zone.loops.loopEnd >= 0)
        v.loopEnd = std::clamp(frames * zone.loops.loopEnd, v.loop + 1, v.end);
    v.releaseLoop = std::clamp(frames * zone.loops.releaseLoop, v.begin, v.end - 1);
    if (p[Snap] > 0) {
        // The Sampler's own loop points snap as the others do (a fresh Travel
        // has none: its loop ends at the snapped end).
        if (zone.loops.loopEnd >= 0)
            v.loopEnd = std::clamp(snap(v.loopEnd), v.loop + 1, v.end);
        v.releaseLoop = std::clamp(snap(v.releaseLoop), v.begin, v.end - 1);
    }
    if (reverse) {
        // Played from the end: position p reads the frame begin + end - 1 - p,
        // and the sustain loop is the same stretch of the sample, entered
        // from above. The release loop stays the last stretch the voice
        // reaches, now the sample's first frames (Live's manual does not say).
        v.reversed = true;
        v.mirror = v.begin + v.end - 1;
        const double low = v.begin + v.end - v.loopEnd, high = v.begin + v.end - v.loop;
        v.loop = low;
        v.loopEnd = high;
    }
    v.position = v.begin;
    v.position2 = v.begin;
    // SC-483: the envelopes start from their initial levels.
    startEnvelope(v.pitchEnvelope, travel_.pitch, e.frame);
    startEnvelope(v.filterEnvelope, travel_.filter, e.frame);
    startEnvelope(v.auxEnvelope, travel_.aux, e.frame);
}
void OneShot::rememberMidiControl(MidiChannels &channels, const engine::Event &e) noexcept {
    if (e.channel >= channels.size() || !std::isfinite(e.value))
        return;
    auto &channel = channels[e.channel];
    if (e.type == engine::EventType::Controller) {
        if (e.paramId == 64)
            channel.sustain = e.value >= .5;
        else if (e.paramId == 1)
            channel.modulation = std::clamp(e.value, 0., 1.);
        else if (e.paramId == controllers::kPitchBend)
            channel.bend = (std::clamp(e.value, 0., 1.) * 2. - 1.) * engine::MpeZone{}.masterBendSemitones;
    } else if (e.type == engine::EventType::NoteExpression && e.noteId == 0 &&
               e.dim == static_cast<std::uint16_t>(ExpressionDim::Pitch)) {
        channel.bend = std::clamp(e.value, -96., 96.);
    }
}
void OneShot::releaseVoice(Voice &v, const std::array<double, Count> &p) noexcept {
    v.held = false;
    v.sustained = false;
    // SC-482: a Classic amp envelope in Trigger plays on through note-off:
    // it releases by itself when its decay ends.
    if (p[Mode] != 0 || static_cast<int>(p[AmpLoopMode]) != LoopTrigger || v.stage == 3) {
        v.stage = 3;
        v.releaseStep =
            v.env / std::max(1., rate_ * (p[Mode] == 0 ? p[Release] : p[FadeOut]) * .001);
    }
    // SC-482: the filter and pitch envelopes release with the note, each in
    // its own time, whatever the mode's amp release is; one in Trigger plays
    // on and releases by itself at its decay's end (SC-482).
    if (static_cast<int>(p[FilterEnvLoopMode]) != LoopTrigger || v.filterEnv.stage == 3)
        v.filterEnv.release(rate_ * p[FilterEnvRelease] * .001);
    if (static_cast<int>(p[PitchEnvLoopMode]) != LoopTrigger || v.pitchEnv.stage == 3)
        v.pitchEnv.release(rate_ * p[PitchEnvRelease] * .001);
}
void OneShot::ModEnvelope::run(double attackSamples, double decaySamples, double sustain) noexcept {
    // The amp envelope's arithmetic: a step, then the value is the sample's.
    if (stage == 0) {
        value = std::min(1., value + 1 / std::max(1., attackSamples));
        if (value >= 1)
            stage = 1;
    } else if (stage == 1) {
        value = std::max(sustain, value - (1 - sustain) / std::max(1., decaySamples));
        if (value <= sustain)
            stage = 2;
    } else if (stage == 2) {
        value = sustain;
    } else {
        value = std::max(0., value - releaseStep);
    }
}
void OneShot::ModEnvelope::release(double releaseSamples) noexcept {
    stage = 3;
    releaseStep = value / std::max(1., releaseSamples);
}
void OneShot::ModEnvelope::runLooped(double attackSamples, double decaySamples, double sustain,
                                  int mode, double loopSamples, double releaseSamples,
                                  double repeat, double fromNote, double fromSong) noexcept {
    // The amp envelope's Loop laws (processSample), on this envelope's level.
    if (stage != 3 && (mode == LoopBeat || mode == LoopSync)) {
        const double beat = mode == LoopSync ? fromSong : fromNote;
        if (std::isnan(next))
            next = (std::floor(beat / repeat) + 1) * repeat;
        if (beat >= next) {
            next = (std::floor(beat / repeat) + 1) * repeat;
            stage = 4;
            returnStep = value / loopSamples;
        }
    }
    if (stage == 4) {
        value = std::max(0., value - returnStep);
        if (value == 0)
            stage = 0;
        return;
    }
    const int before = stage;
    run(attackSamples, decaySamples, sustain);
    if (before == 1 && stage == 2) {
        if (mode == LoopTrigger) {
            release(releaseSamples);
        } else if (mode == LoopLoop) {
            stage = 4;
            returnStep = value / loopSamples;
        }
    }
}
void OneShot::updateSampleZone(SampleZone &zone, const std::array<double, Count> &p) const noexcept {
    zone.tone = {rootKey_, p[Detune], p[Gain], p[Pan] / 50.};
    zone.startPercent = p[Start];
    zone.endPercent = p[End];
    zone.loopLengthPercent = p[LoopLength];
    zone.crossfadePercent = p[Fade];
    zone.looping = p[LoopOn] > 0;
    zone.linearFade = p[LoopFadePower] == 0 || travel_.linearFade;
}
void OneShot::event(const engine::Event &e, SampleZone &zone,
                    std::array<double, Count> &p) noexcept {
    if ((e.type == engine::EventType::ParamValue || e.type == engine::EventType::ParamMod) &&
        e.paramId < Count && std::isfinite(e.value)) {
        const auto id = static_cast<int>(e.paramId);
        if (e.type == engine::EventType::ParamMod)
            modulation_[e.paramId] = e.value;
        else
            values_[e.paramId].store(normal(id, real(id, e.value)), std::memory_order_relaxed);
        p[e.paramId] = real(id, values_[e.paramId].load(std::memory_order_relaxed) +
                                  modulation_[e.paramId]);
    } else if (e.type == engine::EventType::NoteOn && zone.sample) {
        updateSampleZone(zone, p);
        noteOn(e, zone, p);
    } else if (e.type == engine::EventType::NoteOff) {
        for (auto &v : voices_)
            if (v.active && v.held && (e.noteId ? v.id == e.noteId : v.channel == e.channel && v.key == e.dim)) {
                if (p[Mode] != 0 && p[Gate] == 0)
                    continue;
                if (midiChannels_[v.channel].sustain)
                    v.sustained = true;
                else
                    releaseVoice(v, p);
            }
    } else if (e.type == engine::EventType::NoteExpression && e.noteId != 0 &&
               e.dim == static_cast<std::uint16_t>(ExpressionDim::Pitch) &&
               std::isfinite(e.value)) {
        for (auto &v : voices_)
            if (v.active && v.id == e.noteId)
                v.tuning = std::clamp(e.value, -96., 96.);
    } else {
        rememberMidiControl(midiChannels_, e);
        if (e.type == engine::EventType::Controller && e.paramId == 64 && std::isfinite(e.value) && e.value < .5)
            for (auto &v : voices_)
                if (v.active && v.sustained && v.channel == e.channel)
                    releaseVoice(v, p);
    }
}
void OneShot::process(const engine::NodeIo &io) noexcept {
    engine::SnapshotPublisher<Publication>::AudioRead publication(publisher_);
    const Sample *s = publication.valid() ? publication->sample.get() : nullptr;
    processSample(io, s, publication.valid() ? publication->seq : 0, false);
}
void OneShot::processPrepared(const engine::NodeIo& io, const PreparedSample* sample,
                             std::uint64_t generation) noexcept {
    processSample(io, generation ? sample : nullptr, generation, true);
}
void OneShot::processSample(const engine::NodeIo& io, const Sample* s,
                           std::uint64_t generation, bool borrowed) noexcept {
    if (!s || sampleSeq_ != generation || borrowed_ != borrowed) {
        voices_ = {};
        sampleSeq_ = generation;
        borrowed_ = borrowed;
    }
    std::array<double, Count> p{};
    for (int i = 0; i < Count; ++i)
        p[static_cast<std::size_t>(i)] =
            real(i, values_[static_cast<std::size_t>(i)].load(std::memory_order_relaxed) +
                        modulation_[static_cast<std::size_t>(i)]);
    SampleZone zone;
    zone.sample = s;
    zone.loops = travel_;
    updateSampleZone(zone, p);
    // SC-482: the song's position at this block's frame 0, for the amp
    // envelope's Sync (a note latches it at its own frame), and the tempo's
    // quarter notes a sample. The device clock is this segment's own; the
    // block's transport is its first sample's (constant meter assumed).
    {
        double bpm = io.transport ? io.transport->bpm : 120.;
        songQuarters_ = std::numeric_limits<double>::quiet_NaN();
        if (const auto *t = io.deviceTransport; t && t->playing) {
            bpm = t->bpm;
            songQuarters_ = t->quarterNotes;
        } else if (const auto *b = io.transport; b && b->playing) {
            const double beatQuarters = 4. / std::max(1, b->timeSigDenominator);
            songQuarters_ = static_cast<double>(b->bar - 1) * b->timeSigNumerator * beatQuarters +
                            static_cast<double>(b->beat - 1) * beatQuarters +
                            static_cast<double>(b->ticksInQuarter) /
                                static_cast<double>(textproj::kPPQ);
        }
        quarterStep_ = std::isfinite(bpm) && bpm > 0 ? bpm / 60. / rate_ : 2. / rate_;
        if (io.deviceTransport && io.deviceTransport->playing)
            songQuarters_ -= io.blockOffset * quarterStep_;
    }
    int next = 0;
    // Silent and no note to come this block: the events still apply, in
    // order, and the block is silence (a voice's filter is its own, so an
    // idle OneShot has no tail). The Sampler runs 32 of these a block.
    bool sounding = false;
    for (const auto &v : voices_)
        sounding = sounding || v.active;
    bool noteComing = false;
    if (s)
        for (int k = 0; k < io.events.count; ++k)
            noteComing = noteComing || io.events.first[k].type == engine::EventType::NoteOn;
    // SC-482: a synced LFO follows the tempo of this segment, as the amp
    // envelope's Beat and Sync do: the device clock's while it plays (the
    // engine splits segments where the tempo changes), else the block's.
    const double lfoBpm = io.deviceTransport && io.deviceTransport->playing ? io.deviceTransport->bpm
                          : io.transport                                     ? io.transport->bpm
                                                                             : 120.;
    const auto lfoHz = [&] { return p[LfoSync] > 0 ? lfoBpm / 60 / p[LfoBeat] : p[LfoRate]; };
    if (!sounding && !noteComing) {
        const int last = io.blockOffset + io.frames - 1;
        while (next < io.events.count && io.events.first[next].frame <= last) {
            event(io.events.first[next], zone, p);
            ++next;
        }
        // The free-running LFO runs on through silence (SC-482).
        lfoClock_ += io.frames * lfoHz() / rate_;
        lfoClock_ -= std::floor(lfoClock_);
        if (io.out)
            for (int c = 0; c < io.channels; ++c)
                if (io.out[c])
                    std::fill_n(io.out[c] + io.blockOffset, io.frames, 0.f);
        return;
    }
    // Live 12.4 shows Sustain in dB, -70 dB to 0 dB (its level runs
    // 0.000316..1); Vel > Vol blends a fixed level with the velocity. Both
    // laws are ADI's until a Live render measures them (DEV-21). These read
    // only the parameters, so they change only at an event.
    // With every LFO amount at 0 the LFO's value reaches nothing (each use is
    // a product with 0, and x + (-0) is x), so only its phase runs. With LFO
    // filter at 0 the filter's coefficients are the block's (exp2(+-0) is
    // exactly 1), not each voice's each sample.
    double sustain = 0, velocityAmount = 0, level = 0, gFixed = 0, qFixed = 0, rFixed = 0, dFixed = 0;
    double lfoStep = 0;  // the LFO's phase a sample: block-constant
    // SC-482: the filter and pitch envelopes' segments, in samples, and their
    // sustain levels; constant between events, like every parameter here.
    double feAttack = 0, feDecay = 0, feSustain = 0, peAttack = 0, peDecay = 0, peSustain = 0;
    bool classic = true, lfoHeard = true, filterFixed = false, filterEnvHeard = false,
         pitchEnvHeard = false;
    // SC-482: the circuit the chosen type takes, its input gain, and the
    // cutoff's key (octaves an octave of pitch) and velocity (octaves at 1).
    int filterType = 0, circuit = Clean;
    double driveGain = 1, filterKeyAmount = 0, filterVelAmount = 0;
    // SC-482 Morph: on, the low-, band- and high-pass weights Morph sets.
    bool morph = false;
    double morphWeights[3]{};
    // SC-482: the LFO's attack in samples (0: none) and its rate's key amount.
    double lfoAttack = 0, lfoKeyAmount = 0;
    // SC-482: Spread's amount, 0..1 (its voices' pan), and each voice's detune
    // in semitones; 0 plays the one voice the note always played.
    double spreadAmount = 0, spreadSt = 0;
    // SC-482: the amp envelope's Loop mode, Loop time in samples, Repeat.
    int ampLoop = LoopNone;
    double ampLoopSamples = 1, ampRepeat = 1;
    // SC-482: the filter and pitch envelopes' Loop modes, Loop times and
    // releases in samples, and Repeats.
    int feLoop = LoopNone, peLoop = LoopNone;
    double feLoopSamples = 1, peLoopSamples = 1, feRelease = 1, peRelease = 1, feRepeat = 1,
           peRepeat = 1;
    const Travel travel = travel_;  // SC-483: this call's, for every voice
    double warpSourceTempo = 0;
    // The cutoff moved by `octaves`: 0 is the knob's own cutoff (exp2(0) is 1).
    // The caller sums the LFO's, OneShot's envelope, key and velocity, and
    // last the Sampler's filter and Aux envelopes (SC-483) into `octaves`,
    // in the order each chain summed them alone.
    const auto coefficients = [&](double octaves, double &g, double &q) {
        const double hz = std::clamp(p[Cutoff] * std::exp2(octaves), 5., rate_ * .45);
        g = std::tan(pi * hz / rate_);
        // Res 0..125 % (Live's 0..1.25) onto the state-variable filter's Q
        // from 1/sqrt(2) to 10: ADI's law, unmeasured.
        const double res = p[Resonance] / 125.;
        q = .7071067811865476 + res * res * 9.292893218813452;
    };
    const auto settle = [&] {
        sustain = std::pow(10., p[Sustain] / 20.);
        velocityAmount = p[VelToVol] / 100.;
        level = std::pow(10., (zone.tone.gainDb + p[Volume]) / 20.);
        warpSourceTempo = s && p[WarpMode] > 0 ? sourceTempo(*s, p) : 0;
        classic = p[Mode] == 0;
        lfoHeard = p[LfoPitch] != 0 || p[LfoVolume] != 0 || p[LfoPan] != 0 || p[LfoFilter] != 0;
        filterEnvHeard = p[FilterEnvAmount] != 0;
        pitchEnvHeard = p[PitchEnvOn] > 0 && p[PitchEnvAmount] != 0;
        filterType = static_cast<int>(p[FilterType]);
        morph = p[FilterMorphOn] > 0;
        circuit = static_cast<int>(filterType < 2 && !morph ? p[FilterCircuit] : p[FilterCircuitBp]);
        // Drive: every circuit but Clean, on low-, high- and band-pass, and
        // on Morph (ADI's choice: Live's is a reading).
        driveGain = circuit != Clean && (filterType != 3 || morph) ? std::pow(10., p[Drive] / 20.) : 1.;
        if (morph) {
            // The stops low, band, high, notch, low; between two, each
            // weight runs straight from one stop's to the next's.
            static constexpr double stops[5][3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 1}, {1, 0, 0}};
            const double at = std::clamp(p[FilterMorph] / 25., 0., 4.);
            const auto from = static_cast<std::size_t>(std::min(3., std::floor(at)));
            const double t = at - static_cast<double>(from);
            for (std::size_t k = 0; k < 3; ++k)
                morphWeights[k] = stops[from][k] * (1 - t) + stops[from + 1][k] * t;
        }
        filterKeyAmount = p[FilterKey] / 100.;
        filterVelAmount = p[FilterVel] / 100. * kFilterVelocityOctaves;
        filterFixed = p[FilterOn] > 0 && p[LfoFilter] == 0 && !filterEnvHeard &&
                      filterKeyAmount == 0 && filterVelAmount == 0 && !travel.filter.heard() &&
                      !travel.auxReaches(AuxTo::Cutoff);
        lfoStep = lfoHz() / rate_;
        lfoAttack = rate_ * p[LfoAttack] * .001;
        lfoKeyAmount = p[LfoKey] / 100.;
        spreadAmount = p[Spread] / 100.;
        spreadSt = spreadAmount * kSpreadCents / 200.;
        ampLoop = static_cast<int>(p[AmpLoopMode]);
        ampLoopSamples = std::max(1., rate_ * p[AmpLoopTime] * .001);
        ampRepeat = std::max(1e-3, p[AmpRepeat]);
        feLoop = static_cast<int>(p[FilterEnvLoopMode]);
        peLoop = static_cast<int>(p[PitchEnvLoopMode]);
        feLoopSamples = std::max(1., rate_ * p[FilterEnvLoopTime] * .001);
        peLoopSamples = std::max(1., rate_ * p[PitchEnvLoopTime] * .001);
        feRelease = rate_ * p[FilterEnvRelease] * .001;
        peRelease = rate_ * p[PitchEnvRelease] * .001;
        feRepeat = std::max(1e-3, p[FilterEnvRepeat]);
        peRepeat = std::max(1e-3, p[PitchEnvRepeat]);
        feAttack = rate_ * p[FilterEnvAttack] * .001;
        feDecay = rate_ * p[FilterEnvDecay] * .001;
        feSustain = p[FilterEnvSustain] / 100.;
        peAttack = rate_ * p[PitchEnvAttack] * .001;
        peDecay = rate_ * p[PitchEnvDecay] * .001;
        peSustain = p[PitchEnvSustain] / 100.;
        // A voice's cached coefficients were for the old cutoff and resonance.
        for (auto &v : voices_)
            v.cutoffSeen = std::numeric_limits<double>::quiet_NaN();
        if (filterFixed) {
            coefficients(0., gFixed, qFixed);
            rFixed = 1 / qFixed;
            dFixed = 1 + gFixed * (gFixed + rFixed);
        }
    };
    settle();
    // Voice by voice over each stretch between events (a voice's state stays
    // in registers across the stretch), in stretches of at most kStretch for
    // the accumulator on the stack. Each output sample still sums the voices
    // from 0 in voice order, so the result is the sample-by-sample loop's,
    // bit for bit.
    constexpr int kStretch = 64;
    double acc[2][kStretch];
    for (int i = 0; i < io.frames;) {
        const int frame = io.blockOffset + i;
        bool moved = false;
        while (next < io.events.count && io.events.first[next].frame <= frame) {
            event(io.events.first[next], zone, p);
            ++next;
            moved = true;
        }
        if (moved) {
            updateSampleZone(zone, p);
            settle();
        }
        int n = std::min(io.frames - i, kStretch);
        if (next < io.events.count)
            n = std::clamp(io.events.first[next].frame - frame, 1, n);
        const bool rePitch = warpSourceTempo > 0;
        double warpIncrement = 0;
        if (rePitch) {
            const auto *transport = io.transport;
            double bpm = io.deviceTransport ? io.deviceTransport->bpm : transport ? transport->bpm : 120.;
            if (!io.deviceTransport && transport && transport->deviceClock && transport->devicePosition) {
                // Use the same input clock as the unsmoothed MIDI stream.
                // Opting the instrument into graph-wide position routing
                // would also change the timing of saved Warp-off projects.
                const auto *clock = transport->deviceClock;
                const auto sample = clock->inputSample(frame, 0);
                const auto position = transport->devicePosition(transport->deviceClockContext, sample);
                bpm = position.bpm;
                n = std::clamp(clock->inputContiguousFrames(sample, n), 1, n);
                if (position.playing && position.nextChange > sample &&
                    sample > position.nextChange - n)
                    n = static_cast<int>(position.nextChange - sample);
            }
            if (!std::isfinite(bpm) || bpm <= 0)
                bpm = 120.;
            warpIncrement = s->rate / rate_ * (bpm / warpSourceTempo);
            if (!std::isfinite(warpIncrement) || warpIncrement <= 0)
                warpIncrement = s->rate / rate_ * (120. / warpSourceTempo);
        }
        for (int c = 0; c < 2; ++c)
            std::fill_n(acc[c], n, 0.);
        if (s)
            for (auto &v : voices_) {
                // SC-482: LFO < Key scales this voice's LFO rate by its pitch
                // from C3 (100 %: an octave up, twice the rate).
                const double voiceLfoStep =
                    lfoKeyAmount == 0 ? lfoStep
                                      : lfoStep * std::exp2((v.key - 60) / 12. * lfoKeyAmount);
                const bool warpMapped = rePitch && !v.reversed && !s->warpMarkers.empty();
                if (v.active && warpMapped != v.warpMapped) {
                    v.position = s->warpCoordinate(v.position, warpMapped);
                    v.position2 = s->warpCoordinate(v.position2, warpMapped);
                    v.begin = s->warpCoordinate(v.begin, warpMapped);
                    v.end = s->warpCoordinate(v.end, warpMapped);
                    v.loop = s->warpCoordinate(v.loop, warpMapped);
                    v.loopEnd = s->warpCoordinate(v.loopEnd, warpMapped);
                    v.releaseLoop = s->warpCoordinate(v.releaseLoop, warpMapped);
                    v.warpRemainder = v.warpRemainder2 = 0;
                    v.warpMapped = warpMapped;
                }
                for (int k = 0; k < n && v.active; ++k) {
                    // DF-E37 (d): a Classic voice with Loop on keeps looping
                    // through its release (Live's manual for Sampler; reading 3
                    // in the devices log for Simpler) and ends when the release
                    // reaches zero, not at the loop's end with a click.
                    const bool looping = classic && zone.looping && (v.held || v.stage == 3);
                    // SC-483 (the Sampler's layers; a fresh Travel changes
                    // nothing here): after note-off a voice may leave its
                    // sustain loop for the rest of the sample.
                    if (looping && v.stage == 3 && zone.loops.release != 0 && !v.tail) {
                        v.tail = true;
                        v.backward = false;
                        v.backward2 = false;
                    }
                    const bool sustainLoop = looping && !v.tail;
                    const bool tailLoop = looping && v.tail && zone.loops.release >= 2;
                    // The loop the voice is in, if it is in one: from..to.
                    const double from = sustainLoop ? v.loop : v.releaseLoop;
                    const double to = sustainLoop ? v.loopEnd : v.end;
                    // Simpler disables the loop crossfade while warped.
                    const double fadePercent = rePitch ? 0. :
                        sustainLoop ? zone.crossfadePercent : zone.loops.releaseFade * 100;
                    const bool turns = sustainLoop ? zone.loops.pingPong : zone.loops.release == 3;
                    // One read position through the loop it is in: false when
                    // it has run past the end with no loop to hold it (it is
                    // left there). A fresh Travel's loop is OneShot's own.
                    const auto travelOn = [&](double &at, bool &back, double &remainder) {
                        if (back && !(sustainLoop || tailLoop))
                            back = false;
                        if (rePitch) {
                            // The tempo ratio itself is rounded. Recognize the
                            // final rounding step at an exact fitted boundary.
                            const double edge = back ? from : to;
                            if (std::abs(at - edge) <= std::numeric_limits<double>::epsilon() *
                                                          std::max(1., std::abs(edge))) {
                                at = edge;
                                remainder = 0;
                            }
                        }
                        if (back) {
                            if (at <= from) {
                                at = std::min(from + (from - at), to);
                                back = false;
                                remainder = 0;
                            }
                            return true;
                        }
                        if (at < to)
                            return true;
                        if (!(sustainLoop || tailLoop))
                            return false;
                        remainder = 0;
                        if (turns) {
                            at = std::max(to - (at - to), from);
                            back = true;
                        } else {
                            const double overlap = (to - from) * fadePercent / 200.;
                            at = from + overlap + std::fmod(at - to, to - from - overlap);
                        }
                        return true;
                    };
                    // SC-482 Spread: each of the note's two voices loops on
                    // its own; out of the loop, the note ends when both have.
                    const bool spreading = spreadAmount > 0;
                    const bool first = travelOn(v.position, v.backward, v.warpRemainder);
                    const bool second = spreading && travelOn(v.position2, v.backward2, v.warpRemainder2);
                    if (!first && !second) {
                        v.active = false;
                        break;
                    }
                    if (v.stage == 3) {
                        v.env = std::max(0., v.env - v.releaseStep);
                        if (v.env == 0) {
                            v.active = false;
                            break;
                        }
                    } else if (classic) {
                        // SC-482 Beat and Sync: a held note's envelope
                        // restarts each time its count reaches the next
                        // multiple of Repeat, through the return to 0.
                        if (ampLoop >= LoopBeat) {
                            const double beat =
                                (ampLoop == LoopSync && !std::isnan(v.loopSong0) ? v.loopSong0 : 0.) +
                                static_cast<double>(v.played) * v.loopBeatStep;
                            if (std::isnan(v.loopNext))
                                v.loopNext = (std::floor(beat / ampRepeat) + 1) * ampRepeat;
                            if (beat >= v.loopNext) {
                                v.loopNext = (std::floor(beat / ampRepeat) + 1) * ampRepeat;
                                v.stage = 4;
                                v.loopReturnStep = v.env / ampLoopSamples;
                            }
                        }
                        if (v.stage == 0) {
                            v.env =
                                std::min(1., v.env + 1 / std::max(1., rate_ * p[Attack] * .001));
                            if (v.env >= 1)
                                v.stage = 1;
                        } else if (v.stage == 1) {
                            v.env = std::max(sustain,
                                             v.env - (1 - sustain) /
                                                         std::max(1., rate_ * p[Decay] * .001));
                            if (v.env <= sustain) {
                                v.stage = 2;
                                // SC-482: Trigger releases at the decay's end;
                                // Loop returns to 0 and starts again.
                                if (ampLoop == LoopTrigger) {
                                    v.stage = 3;
                                    v.releaseStep = v.env / std::max(1., rate_ * p[Release] * .001);
                                } else if (ampLoop == LoopLoop) {
                                    v.stage = 4;
                                    v.loopReturnStep = v.env / ampLoopSamples;
                                }
                            }
                        } else if (v.stage == 4) {
                            v.env = std::max(0., v.env - v.loopReturnStep);
                            if (v.env == 0)
                                v.stage = 0;
                        } else
                            v.env = sustain;
                    } else
                        v.env = std::min(1., static_cast<double>(v.played + 1) /
                                                 std::max(1., rate_ * p[FadeIn] * .001));
                    // SC-482: they run whether heard or not, so an amount
                    // raised mid-note finds the envelope where it would be.
                    if (feLoop == LoopNone && peLoop == LoopNone) {
                        v.filterEnv.run(feAttack, feDecay, feSustain);
                        v.pitchEnv.run(peAttack, peDecay, peSustain);
                    } else {
                        // SC-482: their Loop choosers; Beat counts from
                        // note-on, Sync on the song's grid (as Beat when the
                        // transport was stopped at note-on).
                        const double fromNote = static_cast<double>(v.played) * v.loopBeatStep;
                        const double fromSong = (std::isnan(v.loopSong0) ? 0. : v.loopSong0) + fromNote;
                        if (feLoop == LoopNone)
                            v.filterEnv.run(feAttack, feDecay, feSustain);
                        else
                            v.filterEnv.runLooped(feAttack, feDecay, feSustain, feLoop, feLoopSamples,
                                                  feRelease, feRepeat, fromNote, fromSong);
                        if (peLoop == LoopNone)
                            v.pitchEnv.run(peAttack, peDecay, peSustain);
                        else
                            v.pitchEnv.runLooped(peAttack, peDecay, peSustain, peLoop, peLoopSamples,
                                                 peRelease, peRepeat, fromNote, fromSong);
                    }
                    double lfo = 0;
                    if (p[LfoOn] > 0) {
                        const int shape = static_cast<int>(p[LfoShape]);
                        if (lfoHeard)
                            lfo = shape == 0   ? std::sin(2 * pi * v.phase)
                                  : shape == 1 ? (v.phase < .5 ? 1. : -1.)
                                  : shape == 2 ? 1 - 4 * std::abs(v.phase - .5)
                                  : shape == 3 ? 1 - 2 * v.phase
                                  : shape == 4 ? 2 * v.phase - 1
                                               : v.random;
                        // SC-482: LFO Attack fades its depth in from note-on.
                        if (lfoAttack > 0)
                            lfo *= std::min(1., static_cast<double>(v.played + 1) / lfoAttack);
                        v.phase += voiceLfoStep;
                        if (v.phase >= 1) {
                            v.phase -= std::floor(v.phase);
                            v.rng = 1664525u * v.rng + 1013904223u;
                            v.random = static_cast<double>(v.rng) / 2147483648. - 1;
                        }
                    }
                    const auto &midi = midiChannels_[v.channel];
                    // SC-483: a loop's own Detune, while the voice is inside
                    // that loop; the instrument's Detune; a Spread voice's own
                    // (a fresh Travel and ticket add 0, which changes no pitch).
                    const double loopCents = (sustainLoop || tailLoop) && v.position >= from
                                                 ? (sustainLoop ? zone.loops.loopDetune : zone.loops.releaseDetune)
                                                 : 0.;
                    // SC-483: the pitch and filter envelopes, in semitones (0 unheard).
                    const bool released = v.stage == 3;
                    const double pitchEnvelope =
                        travel.pitch.heard()
                            ? travel.pitch.amount * v.pitchEnvelope.advance(travel.pitch, released, rate_, quarterStep_)
                            : 0.;
                    const double filterEnvelope =
                        travel.filter.heard()
                            ? travel.filter.amount * v.filterEnvelope.advance(travel.filter, released, rate_, quarterStep_)
                            : 0.;
                    // SC-483: the Aux envelope's two destinations (nothing
                    // moves while it is unheard: + 0 and * 1 are exact).
                    double auxPitch = 0, auxOctaves = 0, auxGain = 1, auxPan = 0;
                    if (travel.aux.heard()) {
                        const double auxLevel = v.auxEnvelope.advance(travel.aux, released, rate_, quarterStep_);
                        for (std::size_t route = 0; route < 2; ++route) {
                            const double by = travel.auxBy[route];
                            switch (static_cast<AuxTo>(travel.auxTo[route])) {
                            case AuxTo::Pitch:
                                auxPitch += kAuxPitch * by * auxLevel;
                                break;
                            case AuxTo::Cutoff:
                                auxOctaves += kAuxOctaves * by * auxLevel;
                                break;
                            case AuxTo::Volume:
                                auxGain *= by >= 0 ? 1 - by * (1 - auxLevel) : 1 + by * auxLevel;
                                break;
                            case AuxTo::Pan:
                                auxPan += by * auxLevel;
                                break;
                            default:
                                break;
                            }
                        }
                    }
                    // SC-483: a Sampler zone's Scale times the keys from the
                    // root (a fresh Travel's 1 changes nothing).
                    double pitch = (p[Mode] == 2 ? 0. : (v.key - zone.tone.root) * travel.keyScale) + p[Transpose] +
                                   zone.tone.detune / 100. + v.tuning + midi.bend + lfo * p[LfoPitch] * midi.modulation +
                                   (loopCents + travel.cents + v.spreadCents) / 100. + pitchEnvelope + auxPitch;
                    // SC-482: OneShot's own pitch envelope and Glide, after the
                    // Sampler's terms (each + 0 when unheard, so either chain
                    // alone plays its own pitch, bit for bit).
                    if (pitchEnvHeard)
                        pitch += v.pitchEnv.value * p[PitchEnvAmount];
                    if (v.glide != 0) {
                        pitch += v.glide;
                        v.glide = std::abs(v.glide) <= std::abs(v.glideStep) ? 0 : v.glide - v.glideStep;
                    }
                    // exp2 only when the pitch moves (an LFO, an expression):
                    // the same pitch gives the same increment, bit for bit.
                    if (!(pitch == v.pitchSeen) || !(spreadSt == v.spreadSeen)) {
                        v.pitchSeen = pitch;
                        v.spreadSeen = spreadSt;
                        if (spreadSt == 0) {
                            v.increment = s->rate / rate_ * std::exp2(pitch / 12.);
                        } else {
                            v.increment = s->rate / rate_ * std::exp2((pitch + spreadSt) / 12.);
                            v.increment2 = s->rate / rate_ * std::exp2((pitch - spreadSt) / 12.);
                        }
                    }
                    // In Re-Pitch, tempo is the only pitch/rate source.
                    const double increment = rePitch ? warpIncrement : v.increment;
                    const double increment2 = rePitch ? warpIncrement : v.increment2;
                    double amplitude = v.gain * v.env * (1 - velocityAmount + velocityAmount * v.velocity) *
                                       level * (1 - p[LfoVolume] / 200. * midi.modulation * (1 - lfo)) * auxGain;
                    const double fadeOutSamples = std::max(1., rate_ * p[FadeOut] * .001);
                    if (!classic && !spreading)
                        amplitude *= std::min(1., (v.end - v.position) / increment / fadeOutSamples);
                    // The loop's crossfade near its end (SC-483: the loop the
                    // voice is in; OneShot's sustain loop with a fresh Travel).
                    const double fade =
                        (sustainLoop || tailLoop) && !turns ? (to - from) * fadePercent / 200. : 0;
                    // SC-482 / SC-483: linear when Constant-power is off or the
                    // Sampler's zone says so; constant power (cos, sin) else.
                    // The sample under a read position, both channels, through
                    // the loop's crossfade (a reversed voice reads mirrored).
                    const auto source = [&](double position, double *x) {
                        const auto sourceFrame = warpMapped ? s->warpCoordinate(position, false) :
                            v.reversed ? v.mirror - position : position;
                        readBoth(*s, sourceFrame, x, travel.interpolation);
                        if (fade > 0 && position > to - fade) {
                            const auto t = (position - (to - fade)) / fade;
                            const double entering = from + position - (to - fade);
                            const double out = zone.linearFade ? 1 - t : std::cos(t * pi * .5),
                                         in = zone.linearFade ? t : std::sin(t * pi * .5);
                            for (int c = 0; c < 2; ++c)
                                x[c] = x[c] * out +
                                       read(*s, v.reversed ? v.mirror - entering : entering, c,
                                            travel.interpolation) *
                                           in;
                        }
                    };
                    // The filter's coefficients: the block's, or this voice's
                    // this sample when the LFO moves the cutoff.
                    double g = gFixed, r = rFixed, d = dFixed;
                    if (p[FilterOn] > 0 && !filterFixed) {
                        double octaves = lfo * p[LfoFilter] * midi.modulation;
                        if (filterEnvHeard)
                            octaves += v.filterEnv.value * p[FilterEnvAmount] / 12.;
                        if (filterKeyAmount != 0)
                            octaves += (p[Mode] == 2 ? 0 : v.key - zone.tone.root) / 12. * filterKeyAmount;
                        if (filterVelAmount != 0)
                            octaves += v.velocity * filterVelAmount;
                        // SC-483: the Sampler's filter and Aux envelopes (+ 0 unheard).
                        octaves += filterEnvelope / 12 + auxOctaves;
                        if (!(octaves == v.cutoffSeen)) {
                            double q = 0;
                            v.cutoffSeen = octaves;
                            coefficients(octaves, v.g, q);
                            v.r = 1 / q;
                            v.d = 1 + v.g * (v.g + v.r);
                        }
                        g = v.g;
                        r = v.r;
                        d = v.d;
                    }
                    double both[2];
                    if (!spreading) {
                        source(v.position, both);
                    } else {
                        // SC-482 Spread: the upper voice panned left by the
                        // amount, the lower right, each at half the level and
                        // with its own fade out; one that has ended is silent.
                        both[0] = both[1] = 0;
                        for (int k2 = 0; k2 < 2; ++k2) {
                            const double at = k2 == 0 ? v.position : v.position2;
                            if (at >= v.end)
                                continue;
                            double heard[2];
                            source(at, heard);
                            double half = .5;
                            if (!classic)
                                half *= std::min(1., (v.end - at) / (k2 == 0 ? increment : increment2) /
                                                         fadeOutSamples);
                            const double side = k2 == 0 ? -spreadAmount : spreadAmount;
                            for (int c = 0; c < 2; ++c)
                                both[c] += heard[c] * half * std::sqrt(1 + (c == 0 ? -side : side));
                        }
                    }
                    for (int c = 0; c < 2; ++c) {
                        double x = both[c];
                        // SC-483: the Sampler's Shaper, before or after the filter.
                        if (travel.shaper != Shape::Off && !travel.shaperAfterFilter)
                            x = shaped(travel.shaper, x, travel.shaperDrive);
                        if (p[FilterOn] > 0 && morph) {
                            x = v.filters[c][0].runMorph(x, g, r, d, morphWeights, circuit, driveGain);
                            if (p[Slope] > 0)
                                x = v.filters[c][1].runMorph(x, g, r, d, morphWeights, circuit, 1.);
                        } else if (p[FilterOn] > 0 && circuit != Clean) {
                            x = v.filters[c][0].runCircuit(x, g, r, d, filterType, circuit, driveGain);
                            if (p[Slope] > 0)
                                x = v.filters[c][1].runCircuit(x, g, r, d, filterType, circuit, 1.);
                        } else if (p[FilterOn] > 0) {
                            x = v.filters[c][0].run(x, g, r, d, filterType);
                            if (p[Slope] > 0)
                                x = v.filters[c][1].run(x, g, r, d, filterType);
                        }
                        if (travel.shaper != Shape::Off && travel.shaperAfterFilter)
                            x = shaped(travel.shaper, x, travel.shaperDrive);
                        double pan = lfo * p[LfoPan] * midi.modulation / 100. + v.pan + auxPan;
                        if (zone.tone.pan != 0 || v.randomPan != 0)
                            pan += zone.tone.pan + v.randomPan;
                        // sqrt(1) is exactly 1: no pan, no square root.
                        acc[c][k] += x * amplitude *
                                     (pan == 0 ? 1. : std::sqrt(std::clamp(1 + (c == 0 ? -pan : pan), 0., 2.)));
                    }
                    const auto advance = [rePitch](double &at, bool back, double step, double &remainder) {
                        if (rePitch) {
                            // Compensate repeated fractional source steps so
                            // a fit does not pick up an extra output sample.
                            const double delta = (back ? -step : step) - remainder;
                            const double updated = at + delta;
                            remainder = (updated - at) - delta;
                            at = updated;
                        } else {
                            remainder = 0;
                            if (back)
                                at -= step;
                            else
                                at += step;
                        }
                    };
                    advance(v.position, v.backward, increment, v.warpRemainder);
                    // Without Spread the second voice rides with the first, so
                    // an amount raised mid-note splits them from where it is.
                    if (!spreading) {
                        v.position2 = v.position;
                        v.backward2 = v.backward;
                        v.warpRemainder2 = v.warpRemainder;
                    } else {
                        advance(v.position2, v.backward2, increment2, v.warpRemainder2);
                    }
                    ++v.played;
                }
            }
        lfoClock_ += n * lfoStep;
        lfoClock_ -= std::floor(lfoClock_);
        if (io.out)
            for (int c = 0; c < io.channels; ++c)
                if (io.out[c])
                    for (int k = 0; k < n; ++k)
                        io.out[c][frame + k] = static_cast<float>(c < 2 ? acc[c][k] : 0);
        i += n;
    }
}
} // namespace adi::device
