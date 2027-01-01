// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/engine/mixer.hpp"
#include <stdexcept>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <queue>
#include <type_traits>

namespace adi::engine {

StereoGainWide panGainsWide(double pan, PanLaw law) noexcept {
    const double p = std::isfinite(pan) ? std::clamp(pan, -1.0, 1.0) : 0.0;
    // THE CENTRE AND THE SIDES ARE EXACT, not computed. A centred track at 0 dB
    // must pass its samples through bit for bit -- ADR-0021's oracle compares
    // bytes, and every project rendered before the strip existed is centred --
    // and a hard side must be silence, not cos(pi/2) = 6e-17.
    const double theta = (p + 1.0) * std::numbers::pi / 4.0;
    switch (law) {
        case PanLaw::EqualPower:
            if (p == -1.0) return {1.0, 0.0};
            if (p == 1.0) return {0.0, 1.0};
            return {std::cos(theta), std::sin(theta)};
        case PanLaw::Balance:
            return p <= 0.0 ? StereoGainWide{1.0, 1.0 + p} : StereoGainWide{1.0 - p, 1.0};
        case PanLaw::Linear:
            return {(1.0 - p) / 2.0, (1.0 + p) / 2.0};
        case PanLaw::Live:
            break;
    }
    if (p == 0.0) return {1.0, 1.0};
    if (p == -1.0) return {std::numbers::sqrt2, 0.0};
    if (p == 1.0) return {0.0, std::numbers::sqrt2};
    return {std::numbers::sqrt2 * std::cos(theta), std::numbers::sqrt2 * std::sin(theta)};
}

StereoGain panGains(double pan, PanLaw law) noexcept {
    // Every float gain was computed in double and rounded once; it still is.
    const StereoGainWide w = panGainsWide(pan, law);
    return {static_cast<float>(w.left), static_cast<float>(w.right)};
}

double faderGain(double volumeDb) noexcept {
    if (std::isnan(volumeDb)) return 1.0;           // named by MixerStrips::sync
    if (volumeDb <= kSilenceDb) return 0.0;          // -inf included
    if (volumeDb == 0.0) return 1.0;                 // exact, for the same reason as the centre
    if (!std::isfinite(volumeDb)) return 1.0;        // +inf
    const double g = std::pow(10.0, volumeDb / 20.0);
    return std::isfinite(g) && g <= static_cast<double>(std::numeric_limits<float>::max()) / 2.0 ? g : 1.0;
}

// ---------------------------------------------------------------------------

const StripLanes* StripLaneBindings::forNode(const StripNode* node) const noexcept {
    // Indexed access avoids MSVC Debug's checked-iterator proxy lock on the
    // audio driver. The owner froze this vector before publication.
    std::size_t first=0,count=entries_.size();
    while(count>0) {
        const std::size_t step=count/2,at=first+step;
        if(std::less<const StripNode*>{}(entries_[at].node,node)) {
            first=at+1;count-=step+1;
        }else count=step;
    }
    return first<entries_.size() && entries_[first].node==node?entries_[first].lanes:nullptr;
}

void StripLaneBindings::add(const StripNode& node,const StripLanes* lanes,std::shared_ptr<void> owner) {
    const auto at=std::lower_bound(entries_.begin(),entries_.end(),&node,
        [](const Entry& entry,const StripNode* wanted){return std::less<const StripNode*>{}(entry.node,wanted);});
    Entry entry{&node,lanes,std::move(owner)};
    if(at!=entries_.end() && at->node==&node)*at=std::move(entry);
    else entries_.insert(at,std::move(entry));
}

const StripLanes* StripNode::lanesFor(const NodeIo& io) const noexcept {
    if(io.transport && io.transport->stripLanes)return io.transport->stripLanes->forNode(this);
    return lanes_.load(std::memory_order_acquire);
}

void StripNode::setStatic(double volumeDb, double pan, PanLaw law, bool audible, bool unmuted) noexcept {
    volumeDb_.store(static_cast<float>(volumeDb), std::memory_order_relaxed);
    pan_.store(static_cast<float>(pan), std::memory_order_relaxed);
    law_.store(static_cast<int>(law), std::memory_order_relaxed);
    hearingGates_.store(static_cast<std::uint8_t>((audible ? kAudible : 0) | (unmuted ? kUnmuted : 0)),
                        std::memory_order_relaxed);
}

void StripNode::setPanMode(PanMode mode,double left,double right) noexcept {
    panLeft_.store(left,std::memory_order_relaxed);
    panRight_.store(right,std::memory_order_relaxed);
    panMode_.store(static_cast<int>(mode),std::memory_order_relaxed);
}

void StripNode::setLanes(const StripLanes* lanes, std::shared_ptr<void> keepAlive) noexcept {
    // The lifetime first, so a graph realised after this sees it; the pointer
    // is published with release so the audio thread sees a whole StripLanes.
    // The lanes it replaces stay alive: the retired graph that may still read
    // them retained their keepAlive when it was realised.
    keepAlive_ = std::move(keepAlive);
    lanes_.store(lanes, std::memory_order_release);
}

void StripNode::setDelay(std::int64_t projectSamples, std::int64_t projectRate) noexcept {
    delayProject_.store(projectSamples, std::memory_order_relaxed);
    delayRate_.store(projectRate > 0 ? projectRate : 48000, std::memory_order_relaxed);
}

std::int32_t StripNode::latencySamples() const noexcept {
    return delayLatency(delayProject_.load(std::memory_order_relaxed), delayRate_.load(std::memory_order_relaxed),
                        sampleRate_.load(std::memory_order_relaxed));
}

std::int32_t StripNode::delayLatency(std::int64_t projectSamples, std::int64_t projectRate,
                                     double renderRate) noexcept {
    // Samples at the project's rate, played at the session's: a project at
    // 48 kHz opened at 96 kHz delays the same TIME, twice the samples.
    const double seconds = static_cast<double>(projectSamples) /
                           static_cast<double>(projectRate > 0 ? projectRate : 48000);
    const double limit = kMaxDelaySeconds * renderRate;
    const double samples = std::clamp(std::round(seconds * renderRate), -limit, limit);
    return static_cast<std::int32_t>(-samples);
}

void StripNode::prepare(double sampleRate, std::int32_t) {
    // Every graph that places this strip prepares it, while the graph before
    // may still be playing it: both values are atomics for that reason.
    sampleRate_.store(sampleRate > 0.0 ? sampleRate : 48000.0, std::memory_order_relaxed);
    // A time, not a count: five milliseconds at every rate ADR-0157 allows.
    const auto frames = std::lround(kRampSeconds * sampleRate);
    rampFrames_.store(static_cast<std::int32_t>(std::max<long>(1, frames)), std::memory_order_relaxed);
}

StripNode::MidiAudibleRun StripNode::midiAudibleRun(const NodeIo& io, std::int32_t frame) const noexcept {
    const auto end = io.blockOffset + io.frames;
    const auto gates = hearingGates_.load(std::memory_order_relaxed);
    if ((gates & kAudible) == 0) return {false, end};
    const bool unmuted = (gates & kUnmuted) != 0;
    const auto* lanes = lanesFor(io);
    const auto* clock = transport_.load(std::memory_order_acquire);
    if (!lanes || !lanes->mute || !clock) return {unmuted, end};
    // Playing, the notes and audio here are `alignedArrival` behind the transport, so the Mute lane
    // is read that far back, as the strip's gains are (SC-695, SC-702). Parked, at the playhead.
    const bool playing = clock->playing();
    const auto sample = playing ? clock->inputSample(frame, io.alignedArrival) : clock->sampleAt(0);
    const bool audible = heldValueAt(*lanes->mute, sample, unmuted ? 0.0 : 1.0) < 0.5;
    if (!playing) return {audible, end};

    std::int64_t remaining = clock->inputContiguousFrames(frame, io.alignedArrival, end - frame);
    const auto next = automationBoundaryAfter(*lanes->mute, sample);
    if (next > sample)
        remaining = std::min(remaining, next - sample);
    return {audible, frame + static_cast<std::int32_t>(remaining)};
}

StripNode::Gains StripNode::desired(const StripLanes* lanes, std::int32_t frame, std::int32_t arrival) noexcept {
    double vol = volumeDb_.load(std::memory_order_relaxed);
    double pan = pan_.load(std::memory_order_relaxed);
    const int law = law_.load(std::memory_order_relaxed);
    const int mode = panMode_.load(std::memory_order_relaxed);
    double left=panLeft_.load(std::memory_order_relaxed),right=panRight_.load(std::memory_order_relaxed);
    const auto gates = hearingGates_.load(std::memory_order_relaxed);
    bool unmuted = (gates & kUnmuted) != 0;
    const Transport* transport=transport_.load(std::memory_order_acquire);
    if (lanes != nullptr && transport != nullptr) {
        // A parked playhead is ONE position. sampleAt answers position + offset
        // whether the transport is playing or not, and reading a block ahead
        // of a stopped playhead made a sloped lane saw at the block rate.
        // Playing, the audio here is `arrival` behind the transport (a slow device before the
        // strip), so the lane is read that far back, on device automation's clock (SC-695).
        // Parked, it is read at the playhead (ADR-0164 d1).
        const bool playing = transport->playing();
        const std::int64_t at = playing ? transport->inputSample(frame, arrival) : transport->sampleAt(0);
        if (lanes->volume != nullptr) vol = valueAt(*lanes->volume, at);
        if (lanes->pan != nullptr) pan = valueAt(*lanes->pan, at);
        if (lanes->panLeft != nullptr) left = valueAt(*lanes->panLeft, at);
        if (lanes->panRight != nullptr) right = valueAt(*lanes->panRight, at);
        if (lanes->mute != nullptr) unmuted = heldValueAt(*lanes->mute, at, unmuted ? 0.0 : 1.0) < 0.5;
        // Keep checked vector iterators off the audio thread in Debug builds.
        for (std::size_t i = 0; unmuted && i < lanes->groupMutes.size(); ++i) {
            const auto& group = lanes->groupMutes[i];
            unmuted = heldValueAt(*group.lane, at, group.muted ? 1.0 : 0.0) < 0.5;
        }
    }
    const bool heard = (gates & kAudible) != 0 && unmuted;
    activatorOff_ = (gates & kAudible) != 0 && !unmuted;
    vol = std::min(vol, volumeCeiling_.load(std::memory_order_relaxed));
    if (!std::isfinite(vol) && !(vol < 0.0)) vol = 0.0;
    if (!std::isfinite(pan)) pan = 0.0;
    if (!std::isfinite(left)) left = -1.0;
    if (!std::isfinite(right)) right = 1.0;
    // Recomputed only when an input moved: a pow and a sin per change, never
    // per sample.
    if (haveLast_ && vol == lastVol_ && pan == lastPan_ && law == lastLaw_ && heard == lastHeard_ &&
        mode==lastPanMode_ && left==lastPanLeft_ && right==lastPanRight_)
        return lastGains_;
    // The gains as if heard, kept for a switched-off group's meter; silence after.
    const double fader = faderGain(vol);
    const StereoGainWide w = panGainsWide(pan, static_cast<PanLaw>(law));
    const StereoGain g = panGains(pan, static_cast<PanLaw>(law));
    Gains out;
    out.g[0] = static_cast<float>(fader * g.left);
    out.g[1] = static_cast<float>(fader * g.right);
    out.g[2] = static_cast<float>(fader);
    out.w[0] = fader * w.left;
    out.w[1] = fader * w.right;
    out.w[2] = fader;
    if(mode==static_cast<int>(PanMode::Split)) {
        // Each input is mono: Live's stereo +/-3dB boost must not boost the
        // unchanged hard-L/hard-R split. Its mono panner is equal power.
        const auto monoLaw=static_cast<PanLaw>(law)==PanLaw::Live?PanLaw::EqualPower:static_cast<PanLaw>(law);
        const auto l=panGainsWide(left,monoLaw),r=panGainsWide(right,monoLaw);
        out.w[0]=fader*l.left;out.w[1]=fader*r.right;
        out.w[3]=fader*r.left;out.w[4]=fader*l.right;
        for(int k=0;k<5;++k)out.g[k]=static_cast<float>(out.w[k]);
    }
    lastWould_ = out;
    if (!heard)
        for (int k = 0; k < 5; ++k) { out.g[k] = 0.0f; out.w[k] = 0.0; }
    lastPanMode_=mode;lastPanLeft_=left;lastPanRight_=right;
    lastVol_ = vol;
    lastPan_ = pan;
    lastLaw_ = law;
    lastHeard_ = heard;
    lastGains_ = out;
    haveLast_ = true;
    return out;
}

template <typename T>
void StripNode::Ramp<T>::retarget(const T (&t)[5], std::int32_t frames) noexcept {
    if (!started) {
        for (int k = 0; k < 5; ++k) cur[k] = to[k] = t[k];
        remaining = 0;
        started = true;
        return;
    }
    if (t[0] == to[0] && t[1] == to[1] && t[2] == to[2] && t[3]==to[3] && t[4]==to[4]) return;
    // A new target, from wherever the gain is now -- mid-ramp included.
    for (int k = 0; k < 5; ++k) {
        to[k] = t[k];
        step[k] = (t[k] - cur[k]) / static_cast<T>(frames);
    }
    remaining = frames;
}

template <typename T>
void StripNode::Ramp<T>::land(const T (&t)[5]) noexcept {
    for (int k = 0; k < 5; ++k) cur[k] = to[k] = t[k];
    remaining = 0;
    started = true;
}

template <typename T>
StripNode::Ramp<T>& StripNode::ramp() noexcept {
    if constexpr (std::is_same_v<T, float>) return ramp32_;
    else return ramp64_;
}

template <typename T>
void StripNode::handover() noexcept {
    constexpr std::int8_t width = std::is_same_v<T, float> ? 32 : 64;
    const std::int8_t last = lastWidth_;
    lastWidth_ = width;
    if (last == 0 || last == width) return;
    using Other = std::conditional_t<std::is_same_v<T, float>, double, float>;
    const Ramp<Other>& from = ramp<Other>();
    Ramp<T>& to = ramp<T>();
    if (from.remaining == 0) {
        // At rest: snap to this width's own exact target on the next
        // retarget, as a strip does when a project opens. At 32 that target
        // is the float gain it always was, so the bytes are 32's own.
        to.started = false;
        return;
    }
    // Mid-ramp: go on from the gain actually playing, toward the same target
    // and in the time that was left; the retarget that follows redirects it
    // to this width's own target if that differs.
    for (int k = 0; k < 5; ++k) {
        to.cur[k] = static_cast<T>(from.cur[k]);
        to.to[k] = static_cast<T>(from.to[k]);
        to.step[k] = static_cast<T>(from.step[k]);
    }
    to.remaining = from.remaining;
    to.started = true;
}

void StripNode::process(const NodeIo& io) noexcept {
    // ADR-0207 d2: one body, at the width the graph hands.
    if (io.wide()) {
        writeTap<double>(preFaderTap_, io, io.in64);
        processGains<double>(io, io.in64, io.out64);
        writeTap<double>(tap_, io, io.out64);
        writeMeter<double>(io, io.out64);
        return;
    }
    writeTap<float>(preFaderTap_, io, io.in);
    processGains<float>(io, io.in, io.out);
    writeTap<float>(tap_, io, io.out);
    writeMeter<float>(io, io.out);
}

void StripNode::silenceTaps(const NodeIo& io) noexcept {
    writeMeter<float>(io, nullptr);
    writeTap<float>(preFaderTap_, io, nullptr);
    writeTap<float>(tap_, io, nullptr);
    // Asleep (ADR-0043): the input is silent, so a gain set meanwhile -- a
    // fader or a send pulled down, a mute -- is landed now, where nobody can
    // hear it. Woken, the strip starts at it, rather than ramping away from
    // the gain it fell asleep at and playing that gain's first 5 ms.
    const Gains d = desired(lanesFor(io), io.blockOffset, io.alignedArrival);
    if (lastWidth_ == 32) ramp32_.land(d.g);
    else if (lastWidth_ == 64) ramp64_.land(d.w);
}

void StripNode::release() {
    meter_.peak.store(0, std::memory_order_relaxed);
    meter_.rms.store(0, std::memory_order_relaxed);
    for (auto& channel : meter_.stereo) {
        channel.peak.store(0, std::memory_order_relaxed);
        channel.rms.store(0, std::memory_order_relaxed);
    }
}

template <typename T>
void StripNode::writeMeter(const NodeIo& io, const T* const* audio) noexcept {
    if (io.frames <= 0 || io.channels <= 0) return;
    if (io.blockOffset == 0) {
        meterPeak_ = meterEnergy_ = meterCount_ = meterFrames_ = 0;
        meterChannelPeak_.fill(0);
        meterChannelEnergy_.fill(0);
    }
    double segmentPeak = 0;
    constexpr double ceiling = std::numeric_limits<float>::max();
    for (std::int32_t c = 0; c < io.channels; ++c) {
        if (audio == nullptr || audio[c] == nullptr) continue;
        double channelPeak = 0, channelEnergy = 0;
        for (std::int32_t i = 0; i < io.frames; ++i) {
            const double sample = static_cast<double>(audio[c][io.blockOffset+i]);
            // Bound only the readout, never the audio. Wide audio can exceed
            // float's range; neither that nor a bad device may publish NaN/Inf.
            const double magnitude = std::isnan(sample) ? 0.0 : std::min(std::abs(sample), ceiling);
            channelPeak = std::max(channelPeak, magnitude);
            channelEnergy += magnitude * magnitude;
        }
        segmentPeak = std::max(segmentPeak, channelPeak);
        meterEnergy_ += channelEnergy;
        if (const auto channel = static_cast<std::size_t>(c); channel < meter_.stereo.size()) {
            // Keep the channel maxima of this segment until the off-group
            // contribution has also been counted. Never replay an earlier part.
            would_.channelPeak[channel] = std::max(would_.channelPeak[channel], channelPeak);
            meterChannelEnergy_[channel] += channelEnergy;
        }
    }
    // SC-622: what a switched-off group would give, metered by processGains;
    // `off` is its activator's state, asleep or given no input included.
    segmentPeak = std::max(segmentPeak, would_.peak);
    meterEnergy_ += would_.energy;
    for (std::size_t channel = 0; channel < meter_.stereo.size(); ++channel) {
        StripMeter::holdPeak(meter_.stereo[channel].heldPeak_, static_cast<float>(would_.channelPeak[channel]));
        meterChannelPeak_[channel] = std::max(meterChannelPeak_[channel], would_.channelPeak[channel]);
        meterChannelEnergy_[channel] += would_.channelEnergy[channel];
    }
    would_ = {};
    const bool off = meterWhenOff_.load(std::memory_order_relaxed) &&
                     (hearingGates_.load(std::memory_order_relaxed) & kAudible) != 0 &&
                     !midiAudibleRun(io, io.blockOffset + io.frames - 1).audible;
    meterPeak_ = std::max(meterPeak_, segmentPeak);
    meterCount_ += static_cast<double>(io.frames) * io.channels;
    meterFrames_ += io.frames;
    meter_.off.store(off, std::memory_order_relaxed);
    meter_.peak.store(static_cast<float>(meterPeak_), std::memory_order_relaxed);
    meter_.rms.store(static_cast<float>(std::sqrt(meterEnergy_ / meterCount_)), std::memory_order_relaxed);
    for (std::size_t channel = 0; channel < meter_.stereo.size(); ++channel) {
        meter_.stereo[channel].peak.store(static_cast<float>(meterChannelPeak_[channel]), std::memory_order_relaxed);
        const auto rms = static_cast<float>(std::sqrt(meterChannelEnergy_[channel] / meterFrames_));
        meter_.stereo[channel].rms.store(rms, std::memory_order_relaxed);
    }
    // A frame can consume the hold between processing parts. Republishing the
    // cumulative callback peak would resurrect an already consumed transient.
    StripMeter::holdPeak(meter_.heldPeak_, static_cast<float>(segmentPeak));
    if (activity_ && segmentPeak > 0.0) activity_->signal();
}

template <typename T>
void StripNode::writeTap(std::atomic<ScopeTap*>& slot, const NodeIo& io,
                         const T* const* audio) noexcept {
    // ADR-0175: a watched strip hands its output to the scope, stamped with
    // the timeline position it is heard at. One relaxed load when unwatched.
    if (ScopeTap* tap = slot.load(std::memory_order_relaxed); tap != nullptr && io.channels > 0) {
        std::atomic_thread_fence(std::memory_order_acquire);
        const Transport* transport=transport_.load(std::memory_order_acquire);
        const bool playing = transport != nullptr && transport->playing();
        const std::int64_t at = transport != nullptr ? transport->sampleAt(playing ? io.blockOffset : 0) : 0;
        const T* l = audio != nullptr && audio[0] != nullptr ? audio[0] + io.blockOffset : nullptr;
        const T* r = audio != nullptr && io.channels > 1 && audio[1] != nullptr ? audio[1] + io.blockOffset : nullptr;
        tap->write(l, r, io.frames, at - tap->latency(), playing);
    }
}

template <typename T>
void StripNode::processGains(const NodeIo& io, const T* const* in, T* const* out) noexcept {
    const StripLanes* lanes = lanesFor(io);
    const bool moving = lanes != nullptr && transport_.load(std::memory_order_acquire) != nullptr &&
                        (lanes->volume != nullptr || lanes->pan != nullptr || lanes->mute != nullptr ||
                         lanes->panLeft != nullptr || lanes->panRight != nullptr || !lanes->groupMutes.empty());
    const std::int32_t off = io.blockOffset;
    // SC-622: a group its activator alone silences meters, on this same sweep
    // of the control grid, its input at the gains it would have on.
    const bool would = meterWhenOff_.load(std::memory_order_relaxed) && in != nullptr;
    const auto meterWould = [this](std::size_t c, double sample) {
        const double m = std::isnan(sample) ? 0.0 : std::min(std::abs(sample), double{std::numeric_limits<float>::max()});
        would_.peak = std::max(would_.peak, m);
        would_.energy += m * m;
        if (c < would_.channelPeak.size()) {
            would_.channelPeak[c] = std::max(would_.channelPeak[c], m);
            would_.channelEnergy[c] += m * m;
        }
    };
    would_ = {};
    auto gainIndex = [](std::int32_t c) { return c < 2 ? c : 2; };
    handover<T>();
    if (restart_.load(std::memory_order_relaxed) && restart_.exchange(false, std::memory_order_acq_rel)) {
        ramp32_.started = false;
        ramp64_.started = false;
    }
    Ramp<T>& r = ramp<T>();
    const std::int32_t frames = rampFrames_.load(std::memory_order_relaxed);
    auto retargetAt = [&](std::int32_t frame) {
        const Gains d = desired(lanes, frame, io.alignedArrival);
        if constexpr (std::is_same_v<T, float>) r.retarget(d.g, frames);
        else r.retarget(d.w, frames);
    };

    retargetAt(off);

    if (!moving && !(would && activatorOff_) && r.remaining == 0 && r.cur[3]==T{0} && r.cur[4]==T{0}) {
        // Steady: one gain per channel for the whole segment.
        for (std::int32_t c = 0; c < io.channels; ++c) {
            T* o = out[c] + off;
            const T* x = (in != nullptr && in[c] != nullptr) ? in[c] + off : nullptr;
            const T g = r.cur[gainIndex(c)];
            if (x == nullptr || g == T{0}) std::fill_n(o, io.frames, T{0});
            else if (g == T{1}) { if (x != o) std::copy_n(x, io.frames, o); }   // in place: a send's second stage
            else for (std::int32_t i = 0; i < io.frames; ++i) o[i] = x[i] * g;
        }
        return;
    }

    for (std::int32_t i = 0; i < io.frames; ++i) {
        // A bound lane is read on a fixed grid of the block, so where a
        // segment boundary falls does not move where it is read.
        if (moving && i > 0 && (off + i) % kControlFrames == 0) retargetAt(off + i);
        if (r.remaining > 0) {
            for (int k = 0; k < 5; ++k) r.cur[k] += r.step[k];
            if (--r.remaining == 0)
                for (int k = 0; k < 5; ++k) r.cur[k] = r.to[k];   // land exactly
        }
        // Capture both inputs before either output: sends can process in place.
        const T left=(in && io.channels>0 && in[0])?in[0][off+i]:T{0};
        const T right=(in && io.channels>1 && in[1])?in[1][off+i]:T{0};
        if(io.channels>0) {
            T value=left*r.cur[0];if(r.cur[3]!=T{0})value+=right*r.cur[3];
            out[0][off+i]=value;
        }
        if(io.channels>1) {
            T value=right*r.cur[1];if(r.cur[4]!=T{0})value+=left*r.cur[4];
            out[1][off+i]=value;
        }
        const bool switchedOff = would && activatorOff_;
        if (switchedOff) {
            const double* w = lastWould_.w;
            const double a = static_cast<double>(left), b = static_cast<double>(right);
            if (io.channels > 0) meterWould(0, a * w[0] + b * w[3]);
            if (io.channels > 1) meterWould(1, b * w[1] + a * w[4]);
        }
        for (std::int32_t c = 2; c < io.channels; ++c) {
            const T x = (in != nullptr && in[c] != nullptr) ? in[c][off + i] : T{0};
            out[c][off + i] = x * r.cur[2];
            if (switchedOff) meterWould(static_cast<std::size_t>(c), static_cast<double>(x) * lastWould_.w[2]);
        }
    }
}

// ---------------------------------------------------------------------------

std::map<std::int64_t, bool> audibleTracks(const rows::Model& model, const GraphPlan& plan) {
    return hearing(model, plan).track;
}

Hearing hearing(const rows::Model& model, const GraphPlan& plan, const HearingFlags& flags) {
    std::map<std::int64_t, const rows::Track*> track;
    for (const rows::Track& t : model.tracks) track[t.id] = &t;
    std::map<std::int64_t, const rows::Routing*> sendRow;
    for (const rows::Routing& r : model.routing)
        if (r.kind == "send") sendRow[r.id] = &r;
    const std::size_t n = plan.nodes.size();

    // Every planned send: its row, its ends, whether it leaves before the
    // fader (Pre), and whether it carries anything -- on, and above silence.
    struct PlannedSend {
        std::int64_t id = 0;
        std::size_t from = 0, to = 0;
        bool pre = false, carries = false;
    };
    std::vector<PlannedSend> sends;
    for (const PlannedEdge& e : plan.edges) {
        if (e.routingId == 0 || e.from >= n || e.to >= n) continue;
        const auto row = sendRow.find(e.routingId);
        const bool carries = row != sendRow.end() && row->second->enabled &&
                             row->second->gainDb > kSilenceDb;   // false for NaN too
        sends.push_back({e.routingId, e.from, e.to, e.tap != Tap::PostFader, carries});
    }

    struct DrumReturnSend {
        std::int64_t id = 0;
        std::int64_t trackId = 0;
        std::size_t from = 0, to = 0;
        double gainDb = 0.0;
    };
    auto activeDrumReturnSends = [](const rows::Model& srcModel, const GraphPlan& srcPlan) {
        std::vector<DrumReturnSend> routes;
        if (!srcModel.drumRackStorage || srcModel.deviceChains.empty()) return routes;
        const DeviceLayout layout(srcModel);
        const std::size_t count = srcPlan.nodes.size();
        auto walk = [&](auto&& self, std::int64_t trackId, std::size_t fromIndex, std::int64_t chainId, bool active) -> void {
            for (const rows::Device* device : layout.devices(chainId)) {
                if (!device->isRack) continue;
                const bool rackActive = active && device->enabled;
                const bool isDrum = device->rackKind == "drum";
                for (const rows::DeviceChain* child : layout.rackChains(device->id)) {
                    self(self, trackId, fromIndex, child->id, rackActive);
                    if (!rackActive || !isDrum || !child->drum || !child->drum->isReturn) continue;
                    for (const rows::DrumSend& send : child->drumSends) {
                        if (!send.returnTrack) continue;
                        const auto toIndex = srcPlan.indexOf(*send.returnTrack);
                        if (!toIndex || *toIndex >= count || srcPlan.nodes[*toIndex].kind != PlannedKind::Return) continue;
                        routes.push_back({send.id, trackId, fromIndex, *toIndex, send.gainDb});
                    }
                }
            }
        };
        for (std::size_t fromIndex = 0; fromIndex < count; ++fromIndex) {
            const std::int64_t trackId = srcPlan.nodes[fromIndex].trackId;
            for (const rows::DeviceChain* chain : layout.trackChains(trackId))
                walk(walk, trackId, fromIndex, chain->id, true);
        }
        return routes;
    };
    const std::vector<DrumReturnSend> drumSends = activeDrumReturnSends(model, plan);

    std::vector<bool> muted(n, false), soloed(n, false), defeat(n, false);
    bool anySolo = false;
    for (std::size_t i = 0; i < n; ++i) {
        const auto it = track.find(plan.nodes[i].trackId);
        if (it == track.end()) continue;
        muted[i] = it->second->muted || plan.nodes[i].trackId==flags.referenceTrack;
        defeat[i] = it->second->soloDefeat;
        // Soloing the master would solo everything it hears, which is nothing
        // a user means; a VCA carries no audio (ADR-0072), so soloing it
        // would solo nothing and silence the rest. Both are ignored rather
        // than refused.
        const PlannedKind kind = plan.nodes[i].kind;
        soloed[i] = it->second->soloed && !flags.soloIsCue && plan.nodes[i].trackId!=flags.referenceTrack && kind != PlannedKind::Master && kind != PlannedKind::Vca;
        anySolo = anySolo || soloed[i];
    }

    // A send's gate is solo's alone: a muted track is silent in its sends at
    // their own first stage, as it is at its strip (SendNode).
    Hearing out;
    if (!anySolo) {
        for (std::size_t i = 0; i < n; ++i) out.track[plan.nodes[i].trackId] = !muted[i];
        for (const PlannedSend& s : sends) out.send[s.id] = true;
        for (const DrumReturnSend& ds : drumSends) out.drumSend[ds.id] = true;
        return out;
    }

    // Main routes only. A sidechain key is not listening, so a soloed track's
    // key source is not kept audible by it (ADR-0163 d4). A send is not a
    // main route either: a return is not a soloed track's group.
    std::vector<std::vector<std::size_t>> down(n), up(n), sentTo(n);
    for (const PlannedEdge& e : plan.edges) {
        if (e.bus != Bus::Main || e.from >= n || e.to >= n || e.routingId != 0) continue;
        down[e.from].push_back(e.to);
        up[e.to].push_back(e.from);
    }
    // MIDI To is also part of the listening path. Soloing one sender
    // needs the receiver, while soloing the receiver needs all its senders.
    for (const auto& source : model.tracks) {
        if (!source.midiTrackOutput) continue;
        const auto from = plan.indexOf(source.id);
        const auto to = plan.indexOf(source.midiTrackOutput->destination);
        if (from && to) {
            down[*from].push_back(*to);
            up[*to].push_back(*from);
        }
    }
    // What Solo in Place keeps open through a send: a return it reaches, as
    // Live keeps a soloed track's returns; any other track (ADI's addition)
    // only through a send that carries something, so a send switched off or
    // fully down never opens that track's own audio.
    for (const PlannedSend& s : sends)
        if (s.carries || plan.nodes[s.to].kind == PlannedKind::Return) sentTo[s.from].push_back(s.to);
    for (const DrumReturnSend& ds : drumSends)
        sentTo[ds.from].push_back(ds.to);

    auto reach = [&](const std::vector<std::vector<std::size_t>>& adj) {
        std::vector<bool> seen(n, false);
        std::queue<std::size_t> q;
        for (std::size_t i = 0; i < n; ++i)
            if (soloed[i]) { seen[i] = true; q.push(i); }
        while (!q.empty()) {
            const std::size_t i = q.front();
            q.pop();
            for (const std::size_t j : adj[i])
                if (!seen[j]) { seen[j] = true; q.push(j); }
        }
        return seen;
    };
    std::vector<bool> fed = reach(down);            // what a soloed track feeds: its group, the master
    const std::vector<bool> feeding = reach(up);    // what feeds it: a soloed group's children
    auto openDown = [&](std::size_t from) {         // `from` and everything it feeds, opened
        bool grew = false;
        std::vector<std::size_t> todo{from};
        while (!todo.empty()) {
            const std::size_t k = todo.back();
            todo.pop_back();
            if (fed[k]) continue;
            fed[k] = true;
            grew = true;
            for (const std::size_t next : down[k]) todo.push_back(next);
        }
        return grew;
    };
    if (flags.soloInPlace) {
        // ADR-0203 d3, Live's Solo in Place: a soloed track's returns stay
        // heard, and whatever they feed. Over sends from anything kept so
        // far, to a fixed point, so a return a soloed group's child sends to
        // is kept -- or, kept all, every return.
        if (flags.keepAllReturns)
            for (std::size_t i = 0; i < n; ++i)
                if (plan.nodes[i].kind == PlannedKind::Return) openDown(i);
        for (bool grew = true; grew;) {
            grew = false;
            for (std::size_t i = 0; i < n; ++i) {
                if (!fed[i] && !feeding[i]) continue;
                for (const std::size_t j : sentTo[i]) grew = openDown(j) || grew;
            }
        }
    }
    // Heard because of the solo, before any mute: the soloed, what feeds
    // them and what they feed, the master, the solo-defeated.
    std::vector<bool> heard(n, false);
    for (std::size_t i = 0; i < n; ++i)
        heard[i] = fed[i] || feeding[i] || defeat[i] || plan.nodes[i].kind == PlannedKind::Master;

    // What a soloed track hears, whoever sends it: the soloed and what feeds
    // them over main routes, then, back over every send that carries into
    // anything already in it -- and every actively monitored non-PostMixer
    // Audio From tap -- the sender, and when the sender's own output is not
    // heard, what feeds the sender over main routes (a group's children, MIDI
    // To senders), whose outputs open into it alone, its own staying closed.
    // So a soloed return hears a group's send, a send's send, and a soloed
    // monitored parallel track hears its Pre FX / Post FX / Plugin Output
    // source's feeders.
    const auto inputMonitored = [&](std::int64_t id) {
        if (flags.monitoredInputs) return flags.monitoredInputs->contains(id);
        const auto it = track.find(id);
        if (it == track.end()) return false;
        const rows::Track& row = *it->second;
        if (row.kind != "audio" || row.frozen) return false;
        if (row.monitorMode != 1 && !(row.monitorMode == 2 && row.recordArmed)) return false;
        std::optional<std::int64_t> parent = row.parentId;
        for (std::size_t depth = 0; parent && depth < n; ++depth) {
            const auto pit = track.find(*parent);
            if (pit == track.end()) break;
            if (pit->second->frozen) return false;
            parent = pit->second->parentId;
        }
        return true;
    };
    const auto reachesDown = [&](std::size_t start, std::size_t target) {
        if (start == target) return true;
        std::vector<bool> seen(n, false);
        std::vector<std::size_t> todo{start};
        seen[start] = true;
        while (!todo.empty()) {
            const std::size_t k = todo.back();
            todo.pop_back();
            for (const std::size_t next : down[k]) {
                if (next == target) return true;
                if (!seen[next]) { seen[next] = true; todo.push_back(next); }
            }
        }
        return false;
    };
    std::vector<std::pair<std::size_t, std::size_t>> taps;
    for (const auto& [receiver, input] : plan.trackInputs) {
        if (input.tap == Tap::PostMixer || !inputMonitored(receiver)) continue;
        const auto from = plan.indexOf(input.sourceTrack);
        const auto to = plan.indexOf(receiver);
        if (from && to && *from < n && *to < n && !reachesDown(*to, *from))
            taps.emplace_back(*from, *to);
    }
    std::vector<bool> feed = feeding, intoSender(n, false);
    const auto hearSender = [&](std::size_t from, std::size_t to) {
        if (!feed[to] || feed[from]) return false;
        feed[from] = true;
        if (heard[from]) return true;
        std::vector<std::size_t> todo(up[from]);
        while (!todo.empty()) {
            const std::size_t k = todo.back();
            todo.pop_back();
            if (intoSender[k]) continue;
            intoSender[k] = feed[k] = true;
            for (const auto prev : up[k]) todo.push_back(prev);
        }
        return true;
    };
    for (bool grew = true; grew;) {
        grew = false;
        for (const auto& s : sends)
            if (s.carries && hearSender(s.from, s.to)) grew = true;
        for (const auto& ds : drumSends)
            if (ds.gainDb > kSilenceDb && hearSender(ds.from, ds.to)) grew = true;
        for (const auto& [from, to] : taps)
            if (hearSender(from, to)) grew = true;
    }
    for (std::size_t i = 0; i < n; ++i)
        out.track[plan.nodes[i].trackId] = !muted[i] && (heard[i] || intoSender[i]);
    // A send is heard when what it reaches is heard by a soloed track, when
    // both its ends are heard, or when it is Pre and Pre sends do not
    // follow solo.
    for (const PlannedSend& s : sends)
        out.send[s.id] = feed[s.to] || (heard[s.from] && heard[s.to]) || (s.pre && !flags.preFollowsSolo);
    for (const DrumReturnSend& ds : drumSends)
        out.drumSend[ds.id] = feed[ds.to] || (heard[ds.from] && heard[ds.to]);
    return out;
}

// ---------------------------------------------------------------------------

std::shared_ptr<StripAutomation> bindStripAutomation(std::shared_ptr<const AutomationProgram> program,
                                                     const std::set<std::int64_t>& overridden) {
    auto out = std::make_shared<StripAutomation>();
    out->program = std::move(program);
    if (!out->program) return out;
    for (const AutomationLaneProgram& lane : out->program->lanes()) {
        const std::string who = "automation_lanes#" + std::to_string(lane.laneId);
        if (lane.ownerKind == "routing") {
            if (lane.paramRef != "gain_db" || lane.valueDomain != "real") {
                out->problems.push_back(who + ": send automation requires gain_db in real dB; not played");
                continue;
            }
            if (!lane.enabled) continue;
            if (out->sendLaneFor.contains(lane.ownerId)) {
                out->problems.push_back(who + ": a second gain_db lane for routing#" + std::to_string(lane.ownerId) + "; the first is played");
                continue;
            }
            out->sendLaneFor[lane.ownerId] = lane.laneId;
            if (!overridden.contains(lane.laneId)) out->bySend[lane.ownerId].volume = &lane;
            continue;
        }
        if (lane.ownerKind != "track") continue;   // devices: ADR-0165's binding; the compiler named the rest
        StripParam param;
        if (lane.paramRef == "volume") param = StripParam::Volume;
        else if (lane.paramRef == "pan") param = StripParam::Pan;
        else if (lane.paramRef == "mute") param = StripParam::Mute;
        else if (lane.paramRef == "panLeft") param = StripParam::PanLeft;
        else if (lane.paramRef == "panRight") param = StripParam::PanRight;
        else if (lane.paramRef == "grooveAmount") continue; // Applied to clip timing before mixing.
        else {
            out->problems.push_back(who + ": a track has no parameter '" + lane.paramRef +
                                    "'; volume, pan, panLeft, panRight and mute are automatable (SPEC 6.9)");
            continue;
        }
        // A fader in dB and a pan in -1..1 are real values; normalized has no
        // meaning for them until a fader curve is decided, and a guess would
        // play the wrong level.
        if (param != StripParam::Mute && lane.valueDomain != "real") {
            out->problems.push_back(who + ": a " + lane.paramRef + " lane must be in real units, not '" +
                                    lane.valueDomain + "'; not played");
            continue;
        }
        if (!lane.enabled) continue;
        const auto key = std::make_pair(lane.ownerId, param);
        if (out->laneFor.count(key)) {
            out->problems.push_back(who + ": a second " + lane.paramRef + " lane for tracks#" +
                                    std::to_string(lane.ownerId) + "; the first is played");
            continue;
        }
        out->laneFor[key] = lane.laneId;
        if (overridden.count(lane.laneId)) continue;   // ADR-0162: known, not bound
        StripLanes& bound = out->byTrack[lane.ownerId];
        if (param == StripParam::Volume) bound.volume = &lane;
        else if (param == StripParam::Pan) bound.pan = &lane;
        else if (param == StripParam::Mute) bound.mute = &lane;
        else if (param == StripParam::PanLeft) bound.panLeft = &lane;
        else bound.panRight = &lane;
    }
    return out;
}

StripControlImage StripNode::captureControls() const {
    StripControlImage out;
    out.config.volumeDb=volumeDb_.load(std::memory_order_relaxed);
    out.config.pan=pan_.load(std::memory_order_relaxed);
    out.config.law=static_cast<PanLaw>(law_.load(std::memory_order_relaxed));
    out.config.panMode=static_cast<PanMode>(panMode_.load(std::memory_order_relaxed));
    out.config.panLeft=panLeft_.load(std::memory_order_relaxed);
    out.config.panRight=panRight_.load(std::memory_order_relaxed);
    out.config.lanes=lanes_.load(std::memory_order_acquire);
    out.config.keepAlive=keepAlive_;
    out.config.delaySamples=delayProject_.load(std::memory_order_relaxed);
    out.config.delayRate=delayRate_.load(std::memory_order_relaxed);
    const auto gates = hearingGates_.load(std::memory_order_relaxed);
    out.audible = (gates & kAudible) != 0;
    out.config.unmuted = (gates & kUnmuted) != 0;
    return out;
}
void StripNode::applyPublishedControls(const StripControlImage& value) noexcept {
    setStatic(value.config.volumeDb,value.config.pan,value.config.law,value.audible,value.config.unmuted);
    setPanMode(value.config.panMode,value.config.panLeft,value.config.panRight);
}
void MixerControlBatch::captureLanes(StripLaneBindings& captured) const {
    for(const auto& value:strips_)captured.add(*value.node,value.image.config.lanes,value.image.config.keepAlive);
    for(const auto& value:sends_)value.node->captureLanes(captured,value.image);
}
void MixerControlBatch::captureLatencies(std::map<const Node*, std::int32_t>& captured, double renderRate) const {
    for (const auto& entry : strips_) {
        const auto& config = entry.image.config;
        captured.emplace(entry.node, StripNode::delayLatency(config.delaySamples, config.delayRate, renderRate));
    }
    for (const auto& entry : sends_) {
        const auto& config = entry.image.source.config;
        captured.emplace(entry.node, StripNode::delayLatency(config.delaySamples, config.delayRate, renderRate));
    }
}
void MixerControlBatch::apply() const noexcept {
    for(const auto& value:strips_)value.node->applyPublishedControls(value.image);
    for(const auto& value:sends_)value.node->applyPublishedControls(value.image);
}
std::shared_ptr<const MixerControlBatch> MixerStrips::prepareControls(
    const rows::Model& model,const Transport* transport,const std::shared_ptr<StripAutomation>& automation,
    bool delayCompensation,const HearingFlags& flags) const {
    // Reuse the single control calculation, including global solo reachability,
    // reference exclusions, split pan and Pre/Post source automation. The
    // isolated nodes are never prepared or placed in an audio graph.
    MixerStrips staged;
    staged.setFormat(channels_,maxFrames_);
    staged.sync(model,transport,automation,delayCompensation,flags);
    auto out=std::make_shared<MixerControlBatch>();
    for(const auto& [id,node]:staged.strips_) {
        const auto target=strips_.find(id);
        if(target==strips_.end())throw std::runtime_error("preview needs a new mixer strip");
        out->strips_.push_back({target->second.get(),node->captureControls()});
    }
    for(const auto& [id,node]:staged.sends_) {
        const auto target=sends_.find(id);
        if(target==sends_.end())throw std::runtime_error("preview needs a new send");
        out->sends_.push_back({target->second.get(),node->captureControls()});
    }
    for(const auto& [id,node]:staged.drumSends_) {
        const auto target=drumSends_.find(id);
        if(target==drumSends_.end())throw std::runtime_error("preview needs a new drum return send");
        out->sends_.push_back({target->second.get(),node->captureControls()});
    }
    return out;
}

void MixerStrips::sync(const rows::Model& model, const Transport* transport,
                       const std::shared_ptr<StripAutomation>& automation,bool delayCompensation, const HearingFlags& flags) {
    problems_.clear();
    const GraphPlan plan = planGraph(model);
    // Solo reachability must account for an enabled automated send that can
    // rise above silence even when its stored knob is fully down. Audio gain
    // still follows the actual curve; no routing/PDC edge changes per sample.
    rows::Model hearingModel;
    hearingModel.tracks = model.tracks;
    // Keep the authored Activator at the strip. Automation can change it,
    // while the solo and reference-track gates keep their independent say.
    for (auto& track : hearingModel.tracks) track.muted = false;
    hearingModel.routing = model.routing;
    hearingModel.devices = model.devices;
    hearingModel.deviceChains = model.deviceChains;
    hearingModel.drumRackStorage = model.drumRackStorage;
    if (automation) for (auto& route : hearingModel.routing) {
        const auto at = automation->bySend.find(route.id);
        if (at == automation->bySend.end() || !at->second.volume) continue;
        const auto& lane = *at->second.volume;
        bool carries = lane.points.empty() && lane.defaultValue > kSilenceDb;
        for (const auto& point : lane.points) carries = carries || point.value > kSilenceDb;
        for (const auto& clip : lane.clipEnvelopes)
            for (const auto& point : clip.points) carries = carries || point.value > kSilenceDb;
        route.gainDb = carries ? 0.0 : kSilenceDb;
    }
    const Hearing hears = hearing(hearingModel, plan, flags);
    const std::map<std::int64_t, bool>& audible = hears.track;
    std::map<std::int64_t, const rows::MixerStrip*> row;
    for (const rows::MixerStrip& s : model.strips) row[s.trackId] = &s;
    std::map<std::int64_t, bool> unmuted;
    for (const rows::Track& t : model.tracks) unmuted[t.id] = !t.muted;

    // ADR-0203 d3: a node for every send the plan made, kept per routing row.
    // Back in the plan after time out of it, in no graph and so never
    // ramped, a send starts at its level, as a new send does, rather than
    // ramping away from the one it last played.
    std::map<std::int64_t, Tap> tapOf;
    for (const PlannedEdge& e : plan.edges)
        if (e.routingId != 0) tapOf[e.routingId] = e.tap;
    std::map<std::int64_t, std::vector<SendNode*>> postSendsOf;   // by source track
    for (const rows::Routing& r : model.routing) {
        if (r.kind != "send" || !tapOf.count(r.id)) continue;
        auto& send = sends_[r.id];
        if (!send) send = std::make_unique<SendNode>();
        else if (!liveSends_.count(r.id)) send->restart();
        if (tapOf[r.id] == Tap::PostFader) postSendsOf[r.srcId].push_back(send.get());
    }
    // A return's send into itself closes a loop through a ring of its own,
    // kept per row as its send is (back in play, it empties itself:
    // FeedbackLoop). Too small for the graphs now built, it is replaced, and
    // the old one kept for any graph still naming it.
    for (const PlannedEdge& e : plan.edges) {
        if (!e.feedback) continue;
        auto& loop = loops_[e.routingId];
        if (loop && !loop->fits(channels_, maxFrames_)) retiredLoops_.push_back(std::move(loop));
        if (!loop) loop = std::make_unique<FeedbackLoop>(channels_, maxFrames_);
    }

    std::map<std::int64_t, bool> present;
    for (const PlannedNode& node : plan.nodes) {
        if (node.kind == PlannedKind::Vca) continue;   // a VCA carries no audio (ADR-0072)
        present[node.trackId] = true;
        auto& strip = strips_[node.trackId];
        if (!strip) strip = std::make_unique<StripNode>();

        StripConfig config;
        config.unmuted = unmuted[node.trackId];
        const std::string who = "tracks#" + std::to_string(node.trackId);
        if (const auto it = row.find(node.trackId); it != row.end()) {
            const rows::MixerStrip& r = *it->second;
            config.volumeDb = r.volumeDb;
            config.pan = r.pan;
            if(r.panMode=="split")config.panMode=PanMode::Split;
            else if(r.panMode!="stereo")problems_.push_back(who+": unknown pan mode '"+r.panMode+"'; stereo is used");
            config.panLeft=std::isfinite(r.panLeft)?std::clamp(r.panLeft,-1.0,1.0):-1.0;
            config.panRight=std::isfinite(r.panRight)?std::clamp(r.panRight,-1.0,1.0):1.0;
            if(!std::isfinite(r.panLeft) || !std::isfinite(r.panRight))
                problems_.push_back(who+": split pan is not finite; default side is used");
            if (r.panLaw >= 0 && r.panLaw <= 3) config.law = static_cast<PanLaw>(r.panLaw);
            else problems_.push_back(who + ": pan law " + std::to_string(r.panLaw) +
                                     " is not one of SPEC 6.9's; Live's is used");
            if (std::isnan(config.volumeDb) || (std::isinf(config.volumeDb) && config.volumeDb > 0.0)) {
                problems_.push_back(who + (std::isnan(config.volumeDb)
                    ? ": volume is not a number; 0 dB is used"
                    : ": volume is not finite; 0 dB is used"));
                config.volumeDb = 0.0;
            }
            if (!std::isfinite(config.pan)) {
                problems_.push_back(who + ": pan is not finite; centre is used");
                config.pan = 0.0;
            }
        }

        // ADR-0172: the track delay, played as latency. The master is the
        // output: there is nothing after it to delay against, and a negative
        // latency there would make the graph's own latency negative.
        std::int64_t delay = 0;
        if (const auto it = row.find(node.trackId); it != row.end()) delay = it->second->delaySamples;
        // Track Delay is suspended with compensation; model/SQL values remain
        // unchanged and re-enabling uses their latest saved values.
        if(!delayCompensation)delay=0;
        const bool isMaster = plan.output && plan.nodes[*plan.output].trackId == node.trackId;
        const std::int64_t rate = model.project.sampleRate > 0 ? model.project.sampleRate : 48000;
        const auto limit = static_cast<std::int64_t>(StripNode::kMaxDelaySeconds * static_cast<double>(rate));
        if (isMaster && delay != 0) {
            problems_.push_back(who + ": the master's delay is not played; there is nothing after "
                                      "the master to delay it against");
            delay = 0;
        } else if (delay > limit || delay < -limit) {
            problems_.push_back(who + ": a delay of " + std::to_string(delay) +
                                " samples is past one second; it is played at one second");
            delay = delay > 0 ? limit : -limit;
        }
        config.delaySamples = delay;
        config.delayRate = rate;

        if (automation) {
            const auto it = automation->byTrack.find(node.trackId);
            if (it != automation->byTrack.end()) {
                config.lanes = &it->second;
                config.keepAlive = automation;
            }
        }
        // The strip plays it at its solo, its Post sends at their first
        // stage without -- set together, so they move as one.
        const auto heard = audible.find(node.trackId);
        strip->configure(config, heard != audible.end() && heard->second, transport);
        strip->setMeterWhenOff(node.kind == PlannedKind::Group);
        if (const auto it = postSendsOf.find(node.trackId); it != postSendsOf.end())
            for (SendNode* send : it->second) send->setSource(config, transport, node.trackId != flags.referenceTrack);
    }
    // A departed track's strip stays, silent, until the session ends.
    for (auto& [id, strip] : strips_) {
        if (present.count(id)) continue;
        strip->setStatic(0.0, 0.0, PanLaw::Live, false);
        strip->setLanes(nullptr, {});
    }

    // Each send plays its own level, pan and switch. Post Mixer takes the
    // source strip configured above. Post FX takes the source mute and its
    // automation. Pre FX takes a neutral source before the strip. The
    // send's solo gate comes from hearing().
    std::set<std::int64_t> live;
    for (const rows::Routing& r : model.routing) {
        if (r.kind != "send" || !tapOf.count(r.id)) continue;
        SendNode& send = *sends_[r.id];
        const std::string who = "routing#" + std::to_string(r.id);
        const StripLanes* gainLanes = nullptr;
        if (automation) {
            const auto at = automation->bySend.find(r.id);
            if (at != automation->bySend.end()) gainLanes = &at->second;
        }
        if (!gainLanes && std::isnan(r.gainDb)) problems_.push_back(who + ": the send's level is not a number; it is silent");
        else if (!gainLanes && r.gainDb > kSendTopDb)
            problems_.push_back(who + ": a send level of " + std::to_string(r.gainDb) + " dB is past the top, " +
                                std::to_string(kSendTopDb) + " dB, and is played there");
        double pan = r.pan;
        if (!std::isfinite(pan)) {
            problems_.push_back(who + ": the send's pan is not finite; centre is used");
            pan = 0.0;
        }
        if (tapOf[r.id] == Tap::PreFx) {
            // Reused send nodes must lose their previous tap's controls.
            // Reference tracks remain excluded from Main and sends.
            send.setSource({}, transport, r.srcId != flags.referenceTrack);
        } else if (tapOf[r.id] == Tap::PostFx) {
            StripConfig pre;
            pre.unmuted = unmuted[r.srcId];
            const AutomationLaneProgram* lane = nullptr;
            if (automation) {
                const auto it = automation->byTrack.find(r.srcId);
                if (it != automation->byTrack.end()) lane = it->second.mute;
            }
            if (lane != nullptr) {
                // A new holder each time, never the old one rewritten: the
                // audio thread may be reading the lanes the last graph was given.
                struct Held {
                    StripLanes lanes;
                    std::shared_ptr<void> program;
                };
                auto held = std::make_shared<Held>();
                held->lanes.mute = lane;
                held->program = automation;
                pre.lanes = &held->lanes;
                pre.keepAlive = std::move(held);
            }
            send.setSource(pre, transport, r.srcId != flags.referenceTrack);
        }
        const auto gate = hears.send.find(r.id);
        send.set(r.gainDb, pan, PanLaw::Live, r.enabled && gate != hears.send.end() && gate->second);
        send.setAutomation(gainLanes, gainLanes ? automation : std::shared_ptr<void>{});
        live.insert(r.id);
    }
    for (auto& [id, send] : sends_)
        if (!live.count(id)) { send->set(kSilenceDb, 0.0, PanLaw::Live, false); send->setAutomation(nullptr, {}); }
    liveSends_ = std::move(live);

    // Drum Return -> Song Return routes follow their host track's mute, any
    // enclosing group's mute, and global solo reachability from hearing().
    std::set<std::int64_t> liveDrum;
    if (model.drumRackStorage && !model.deviceChains.empty()) {
        std::map<std::int64_t, const rows::Track*> trackById;
        for (const rows::Track& t : model.tracks) trackById[t.id] = &t;
        const auto muteLane = [&](std::int64_t id) -> const AutomationLaneProgram* {
            if (!automation || !transport) return nullptr;
            const auto it = automation->byTrack.find(id);
            return it == automation->byTrack.end() ? nullptr : it->second.mute;
        };
        // Only static mutes can close the gate for the whole graph. Evaluate
        // automated Groups at the same transport position as the host strip.
        auto bindGroupMutes = [&](std::int64_t trackId, StripLanes& lanes) {
            std::set<std::int64_t> seen{trackId};
            const auto selfTrack = trackById.find(trackId);
            if (selfTrack == trackById.end()) return true;
            for (std::optional<std::int64_t> cur = selfTrack->second->parentId; cur && seen.insert(*cur).second;) {
                const auto it = trackById.find(*cur);
                if (it == trackById.end()) break;
                if (const auto* lane = muteLane(*cur))
                    lanes.groupMutes.push_back({lane, it->second->muted});
                else if (it->second->muted)
                    return false;
                cur = it->second->parentId;
            }
            return true;
        };
        const DeviceLayout layout(model);
        auto syncDrumChain = [&](auto&& self, std::int64_t trackId, std::int64_t chainId, bool active) -> void {
            for (const rows::Device* device : layout.devices(chainId)) {
                if (!device->isRack) continue;
                const bool rackActive = active && device->enabled;
                const bool isDrum = device->rackKind == "drum";
                for (const rows::DeviceChain* child : layout.rackChains(device->id)) {
                    self(self, trackId, child->id, rackActive);
                    if (!rackActive || !isDrum || !child->drum || !child->drum->isReturn) continue;
                    for (const rows::DrumSend& ds : child->drumSends) {
                        if (!ds.returnTrack) continue;
                        const auto toIndex = plan.indexOf(*ds.returnTrack);
                        if (!toIndex || plan.nodes[*toIndex].kind != PlannedKind::Return) continue;
                        auto& drumSend = drumSends_[ds.id];
                        if (!drumSend) drumSend = std::make_unique<SendNode>();
                        else if (!liveDrumSends_.count(ds.id)) drumSend->restart();
                        StripConfig pre;
                        pre.unmuted = unmuted[trackId];
                        StripLanes lanes;
                        lanes.mute = muteLane(trackId);
                        const bool groupsOpen = bindGroupMutes(trackId, lanes);
                        if (lanes.mute || !lanes.groupMutes.empty()) {
                            struct Held {
                                StripLanes lanes;
                                std::shared_ptr<void> program;
                            };
                            auto held = std::make_shared<Held>();
                            held->lanes = std::move(lanes);
                            held->program = automation;
                            pre.lanes = &held->lanes;
                            pre.keepAlive = std::move(held);
                        }
                        drumSend->setSource(pre, transport, groupsOpen && trackId != flags.referenceTrack);
                        const auto gate = hears.drumSend.find(ds.id);
                        drumSend->set(ds.gainDb, 0.0, PanLaw::Live, gate != hears.drumSend.end() && gate->second);
                        drumSend->setAutomation(nullptr, {});
                        liveDrum.insert(ds.id);
                    }
                }
            }
        };
        for (const PlannedNode& node : plan.nodes)
            for (const rows::DeviceChain* chain : layout.trackChains(node.trackId))
                syncDrumChain(syncDrumChain, node.trackId, chain->id, true);
    }
    for (auto& [id, drumSend] : drumSends_)
        if (!liveDrum.count(id)) { drumSend->set(kSilenceDb, 0.0, PanLaw::Live, false); drumSend->setAutomation(nullptr, {}); }
    liveDrumSends_ = std::move(liveDrum);
}

std::shared_ptr<StripLaneBindings> MixerStrips::captureLanes() const {
    auto captured=std::make_shared<StripLaneBindings>();
    captured->entries_.reserve(strips_.size()+(sends_.size()+drumSends_.size())*2);
    auto retain=[&](const StripNode& node) {
        captured->entries_.push_back({&node,node.lanes_.load(std::memory_order_acquire),node.sourceLifetime()});
    };
    for(const auto& [id,strip]:strips_) { (void)id;retain(*strip); }
    for(const auto& [id,send]:sends_) { (void)id;retain(send->source_);retain(send->gain_); }
    for(const auto& [id,drumSend]:drumSends_) { (void)id;retain(drumSend->source_);retain(drumSend->gain_); }
    std::sort(captured->entries_.begin(),captured->entries_.end(),
        [](const auto& left,const auto& right){return std::less<const StripNode*>{}(left.node,right.node);});
    return captured;
}

void SendNode::process(const NodeIo& io) noexcept {
    // The source's stage into the output, then the send's own on it in place.
    source_.process(io);
    NodeIo own = io;
    own.in = io.out;
    own.in64 = io.out64;
    own.sidechain = nullptr;
    own.sidechain64 = nullptr;
    gain_.process(own);
}

SendNode* MixerStrips::sendFor(std::int64_t routingId) noexcept {
    const auto it = sends_.find(routingId);
    return it == sends_.end() ? nullptr : it->second.get();
}

SendNode* MixerStrips::drumSendFor(std::int64_t sendId) noexcept {
    const auto it = drumSends_.find(sendId);
    return it == drumSends_.end() ? nullptr : it->second.get();
}

FeedbackLoop* MixerStrips::loopFor(std::int64_t routingId) noexcept {
    const auto it = loops_.find(routingId);
    return it == loops_.end() ? nullptr : it->second.get();
}

// ---------------------------------------------------------------------------
// FeedbackLoop (ADR-0203 d3)
// ---------------------------------------------------------------------------

FeedbackLoop::FeedbackLoop(std::int32_t channels, std::int32_t maxFrames)
    : channels_(channels > 0 ? channels : 1),
      capacity_(2 * std::max(maxFrames, kMinBlock)),
      ring_(static_cast<std::size_t>(channels_) * static_cast<std::size_t>(capacity_), 0.0),
      pendingDelay_(std::clamp(maxFrames, 1, capacity_ / 2)) {}

bool FeedbackLoop::fits(std::int32_t channels, std::int32_t maxFrames) const noexcept {
    return channels == channels_ && maxFrames <= capacity_ / 2;
}

void FeedbackLoop::prepareFormat(double sampleRate, std::int32_t maxFrames) noexcept {
    pendingDelay_.store(std::clamp(maxFrames, 1, capacity_ / 2), std::memory_order_relaxed);
    const double was = rate_.exchange(sampleRate, std::memory_order_relaxed);
    if (was != 0.0 && was != sampleRate) restart_.store(true, std::memory_order_release);
}

void FeedbackLoop::read(const NodeIo& io) noexcept {
    if (io.blockOffset == 0) {
        // A block starts: what changed since the last one lands here, where
        // the writer cannot be halfway through it.
        if (restart_.exchange(false, std::memory_order_acq_rel)) empty();
        delay_ = pendingDelay_.load(std::memory_order_relaxed);
        blockStart_ = clock_;
    }
    const std::int64_t from = blockStart_ + io.blockOffset - delay_;
    const std::int64_t to = from + io.frames;
    // What may be played of [from, to): not played already (nor emptied),
    // and written. Silence either side of it.
    const std::int64_t lo = std::max(from, readEnd_);
    const std::int64_t hi = std::max(lo, std::min(to, writtenEnd_));
    for (std::int32_t c = 0; c < io.channels; ++c) {
        const double* src = c < channels_ ? lane(c) : nullptr;
        for (std::int64_t q = from; q < to; ++q) {
            const double v = (src != nullptr && q >= lo && q < hi) ? src[slot(q)] : 0.0;
            const auto i = static_cast<std::size_t>(io.blockOffset + (q - from));
            if (io.wide()) io.out64[c][i] = v;
            else io.out[c][i] = static_cast<float>(v);
        }
    }
    readEnd_ = std::max(readEnd_, to);
    clock_ = blockStart_ + io.blockOffset + io.frames;
}

void FeedbackLoop::write(const NodeIo& io) noexcept {
    const std::int64_t at = blockStart_ + io.blockOffset;
    // Blocks this writer was not run for are silence, not what the ring held
    // before them.
    for (std::int64_t q = std::max(writtenEnd_, at - capacity_); q < at; ++q)
        for (std::int32_t c = 0; c < channels_; ++c) lane(c)[slot(q)] = 0.0;
    for (std::int32_t c = 0; c < channels_; ++c) {
        double* dst = lane(c);
        const bool here = c < io.channels;
        const double* in64 = here && io.in64 != nullptr ? io.in64[c] : nullptr;
        const float* in = here && io.in != nullptr ? io.in[c] : nullptr;
        for (std::int32_t i = 0; i < io.frames; ++i) {
            const auto k = static_cast<std::size_t>(io.blockOffset + i);
            double x = in64 != nullptr ? in64[k] : in != nullptr ? static_cast<double>(in[k]) : 0.0;
            if (!std::isfinite(x)) {
                guarded_.fetch_add(1, std::memory_order_relaxed);
                x = 0.0;
            } else if (std::fabs(x) < kFloor) {
                x = 0.0;
            } else if (std::fabs(x) > kCeiling) {
                guarded_.fetch_add(1, std::memory_order_relaxed);
                x = std::copysign(kCeiling, x);
            }
            dst[slot(at + i)] = x;
        }
    }
    writtenEnd_ = std::max(writtenEnd_, at + io.frames);
}

StripNode* MixerStrips::stripFor(std::int64_t trackId) noexcept {
    const auto it = strips_.find(trackId);
    return it == strips_.end() ? nullptr : it->second.get();
}

}  // namespace adi::engine
