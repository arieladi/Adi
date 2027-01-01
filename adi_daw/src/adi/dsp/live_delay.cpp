/*
 * sst-effects - an open source library of audio effects
 * built by Surge Synth Team.
 *
 * Copyright 2018-2023, various authors, as described in the GitHub
 * transaction log.
 *
 * sst-effects is released under the GNU General Public Licence v3
 * or later (GPL-3.0-or-later). The license is found in the "LICENSE"
 * file in the root of this repository, or at
 * https://www.gnu.org/licenses/gpl-3.0.en.html
 *
 * The majority of these effects at initiation were factored from
 * Surge XT, and so git history prior to April 2023 is found in the
 * surge repo, https://github.com/surge-synthesizer/surge
 *
 * All source in sst-effects available at
 * https://github.com/surge-synthesizer/sst-effects
 */

// ADI scalar adaptation of Surge's dual circular-buffer feedback/crossfeed
// topology. Live controls and interpolation/transition implementations are ADI.
#include "adi/dsp/live_delay.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
namespace adi::dsp {
LiveDelay::LiveDelay() {
    for (int i = 0; i < Count; ++i)
        p_[static_cast<std::size_t>(i)] = ranges[i].initial;
}
void LiveDelay::prepare(double sr) {
    rate_ = std::isfinite(sr) && sr > 0 ? sr : 48000;
    for (auto &l : lanes_) {
        l.ring.assign(static_cast<std::size_t>(rate_ * 21) + 8, 0);
        l.current = l.hp1 = l.hp2 = l.lp1 = l.lp2 = 0;
        l.remaining = 0;
        l.fade = 0;
    }
    length_ = static_cast<int>(std::clamp(rate_ * .005, 1., 1920.));
    left_ = 0;
    write_ = 0;
    started_ = false;
    phase_ = from_ = to_ = 0;
    random_ = 0x12345678u;
}
void LiveDelay::set(Param key, double v) noexcept {
    if (key < 0 || key >= Count || !std::isfinite(v))
        return;
    v = std::clamp(v, ranges[key].low, ranges[key].high);
    if (p_[static_cast<std::size_t>(key)] != v) left_ = length_;
    p_[static_cast<std::size_t>(key)] = v;
    // Keep both stored values for unlink. A live edit leads its pair until
    // Link is sent again, last in a snapshot, restoring the left side as leader.
    if (key == LeftMs)
        msFromRight_ = false;
    else if (key == RightMs && p_[Link] >= 0.5)
        msFromRight_ = true;
    else if (key == LeftSync)
        syncFromRight_ = false;
    else if (key == RightSync && p_[Link] >= 0.5)
        syncFromRight_ = true;
    else if (key == LeftNotes)
        notesFromRight_ = false;
    else if (key == RightNotes && p_[Link] >= 0.5)
        notesFromRight_ = true;
    else if (key == Link)
        msFromRight_ = syncFromRight_ = notesFromRight_ = false;
}
void LiveDelay::tempo(double v) noexcept {
    if (std::isfinite(v))
        bpm_ = std::clamp(v, 20., 999.);
}
double LiveDelay::read(const Lane &l, double delay) const noexcept {
    delay = std::clamp(delay, 2., static_cast<double>(l.ring.size() - 4));
    const auto whole = static_cast<std::size_t>(delay);
    const double t = delay - static_cast<double>(whole);
    const auto at = (write_ + l.ring.size() - whole) % l.ring.size();
    const double b = l.ring[at], c = l.ring[(at + l.ring.size() - 1) % l.ring.size()];
    if (p_[HiQuality] < 0.5)
        return b + (c - b) * t;
    const double a = l.ring[(at + 1) % l.ring.size()],
                 d = l.ring[(at + l.ring.size() - 2) % l.ring.size()];
    return b + 0.5 * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
}
void LiveDelay::process(const float *inL, const float *inR, float *outL, float *outR,
                        std::size_t n) noexcept {
    if (lanes_[0].ring.empty()) {
        std::fill(outL, outL + n, 0.f);
        std::fill(outR, outR + n, 0.f);
        return;
    }
    if (!started_) {
        smooth_ = p_;
        left_ = 0;
    }
    auto &p = p_;
    const int rateMode = static_cast<int>(std::round(p[RateMode]));
    double hz = rateMode == 0   ? p[RateHz]
                : rateMode == 1 ? 1000 / p[RateMs]
                                : bpm_ / (60 * p[RateBeats]);
    if (rateMode == 3)
        hz *= 1.5;
    if (rateMode == 4)
        hz /= 1.5;
    if (rateMode == 5)
        hz *= 4;
    for (std::size_t i = 0; i < n; ++i) {
        if (left_) {
            for (auto id : {Mix, Feedback, EqualLoudness, Freeze, PingPong, Filter, Width, Freq, LfoFilter})
                smooth_[id] += (p[id] - smooth_[id]) / left_;
            --left_;
        }
        const std::array<double, 2> input{inL[i], inR[i]};
        phase_ += hz / rate_;
        if (phase_ >= 1) {
            phase_ -= std::floor(phase_);
            from_ = to_;
            random_ ^= random_ << 13;
            random_ ^= random_ >> 17;
            random_ ^= random_ << 5;
            to_ = 2 * static_cast<double>(random_) / 4294967295. - 1;
        }
        const double morph = 0.01 + 0.98 * p[Morph] / 100;
        const double phase =
            phase_ < morph ? phase_ / (2 * morph) : 0.5 + (phase_ - morph) / (2 * (1 - morph));
        const int wave = static_cast<int>(std::round(p[Wave]));
        double lfo = std::sin(2 * std::numbers::pi * phase);
        if (wave == 1)
            lfo = 1 - 4 * std::abs(phase - 0.5);
        if (wave == 2)
            lfo = 2 * phase - 1;
        if (wave == 3)
            lfo = 1 - 2 * phase;
        if (wave == 4)
            lfo = phase < 0.5 ? 1 : -1;
        if (wave == 5)
            lfo = to_;
        if (wave == 6)
            lfo = from_ + (to_ - from_) * phase_;
        std::array<double, 2> wet{};
        for (std::size_t c = 0; c < 2; ++c) {
            auto &lane = lanes_[c];
            const bool linked = p[Link] >= 0.5;
            const bool rightSync = linked ? syncFromRight_ : (c == 1);
            const bool rightNotes = linked ? notesFromRight_ : (c == 1);
            const bool rightMs = linked ? msFromRight_ : (c == 1);
            const bool sync = p[rightSync ? RightSync : LeftSync] >= 0.5;
            const double seconds = sync ? std::round(p[rightNotes ? RightNotes : LeftNotes]) * 15 / bpm_
                                        : p[rightMs ? RightMs : LeftMs] / 1000;
            const double offset = 1 + p[c == 0 ? LeftOffset : RightOffset] / 100;
            const double target =
                std::clamp(seconds * offset * rate_ * (1 + 0.25 * p[LfoDelay] / 100 * lfo), 2.,
                           static_cast<double>(lane.ring.size() - 4));
            if (!started_)
                lane.current = target;
            const int transition = static_cast<int>(std::round(p[Transition]));
            if (transition != 1) lane.remaining = 0;
            if (transition == 0) {
                // Limit playback speed during Repitch. For a large edit,
                // blend to a second head rather than race through the ring.
                const double delta = target - lane.current;
                if (!lane.fade && std::abs(delta) >= rate_ * .01) {
                    lane.previous = lane.current;
                    lane.current = target;
                    lane.fade = length_;
                } else {
                    const double move = delta *
                        (1 - std::exp(-1 / (rate_ * (p[HiQuality] >= 0.5 ? 0.02 : 0.005))));
                    lane.current += std::clamp(move, -.35, .35);
                }
                wet[c] = read(lane, lane.current);
                if (lane.fade) {
                    wet[c] += (read(lane, lane.previous) - wet[c]) * lane.fade / length_;
                    --lane.fade;
                }
            } else if (transition == 1) {
                // A rolling 10 ms crossfade. Replace one tenth of the wet
                // signal per ms, so a new target joins the fade within 1 ms
                // without moving a head that still has audible weight.
                if (!lane.remaining && std::abs(target - lane.current) > .001) {
                    lane.heads.fill(lane.current);
                    lane.next = 0;
                    lane.elapsed = 0;
                    lane.remaining = lane.heads.size();
                }
                if (lane.remaining) {
                    if (lane.elapsed == 0) {
                        if (std::abs(target - lane.current) > .001) lane.remaining = lane.heads.size();
                        lane.current = target;
                    }
                    const double frames = std::max(1., std::round(rate_ * .001));
                    const double fade = ++lane.elapsed / frames;
                    double last = lane.current, sample = read(lane, last), sum = sample * fade;
                    for (std::size_t j = 0; j < lane.heads.size(); ++j) {
                        if (lane.heads[j] != last) {
                            last = lane.heads[j];
                            sample = read(lane, last);
                        }
                        sum += sample * (j == lane.next ? 1 - fade : 1);
                    }
                    wet[c] = sum / static_cast<double>(lane.heads.size());
                    if (lane.elapsed >= frames) {
                        lane.elapsed = 0;
                        lane.heads[lane.next] = lane.current;
                        lane.next = (lane.next + 1) % lane.heads.size();
                        --lane.remaining;
                    }
                } else {
                    wet[c] = read(lane, lane.current);
                }
            } else {
                lane.current = target;
                wet[c] = read(lane, target);
            }
        }
        started_ = true;
        for (std::size_t c = 0; c < 2; ++c) {
            auto &lane = lanes_[c];
            const double ping = smooth_[PingPong];
            const double feedback = wet[c] + ping * (wet[1 - c] - wet[c]);
            const double mono = c == 0 ? (input[0] + input[1]) * .5 : 0.;
            const double feed = input[c] + ping * (mono - input[c]);
            const double direct = feed + feedback * smooth_[Feedback] / 100;
            double value = direct;
            {   // Keep the loop filter warm through bypass and Freeze.
                const double center = smooth_[Freq] * std::exp2(4 * smooth_[LfoFilter] / 100 * lfo);
                const double lo = std::clamp(center * std::exp2(-smooth_[Width] / 2), 10., rate_ * 0.45);
                const double hi = std::clamp(center * std::exp2(smooth_[Width] / 2), lo, rate_ * 0.49);
                // DEV-22: 12 dB/oct each side, as Live 12.4's Delay measures (at
                // 71 Hz its loop filter turns the phase +79 degrees; one pole
                // gives +41): a Butterworth high-pass then low-pass, TPT SVFs.
                const auto svf = [&](double x, double fc, double &i1, double &i2, bool highpass) {
                    constexpr double k = std::numbers::sqrt2;
                    const double g = std::tan(std::numbers::pi * fc / rate_), a1 = 1 / (1 + g * (g + k)),
                                 a2 = g * a1, a3 = g * a2;
                    const double v3 = x - i2, v1 = a1 * i1 + a2 * v3, v2 = i2 + a2 * i1 + a3 * v3;
                    i1 = 2 * v1 - i1;
                    i2 = 2 * v2 - i2;
                    if (std::abs(i1) < 1e-30) {
                        i1 = 0;
                    }
                    if (std::abs(i2) < 1e-30) {
                        i2 = 0;
                    }
                    return highpass ? x - k * v1 - v2 : v2;
                };
                value = svf(svf(value, lo, lane.hp1, lane.hp2, true), hi, lane.lp1, lane.lp2, false);
            }
            value = direct + smooth_[Filter] * (value - direct);
            value += smooth_[Freeze] * (feedback - value);
            lane.ring[write_] = static_cast<float>(std::abs(value) < 1e-30 ? 0 : value);
            const double mix = smooth_[Mix] / 100;
            const double linear = input[c] * (1 - mix) + wet[c] * mix;
            const double equal = input[c] * std::cos(mix * std::numbers::pi / 2) +
                                 wet[c] * std::sin(mix * std::numbers::pi / 2);
            const float result = static_cast<float>(linear + smooth_[EqualLoudness] * (equal - linear));
            if (c == 0)
                outL[i] = result;
            else
                outR[i] = result;
        }
        write_ = (write_ + 1) % lanes_[0].ring.size();
    }
}
} // namespace adi::dsp
