// SPDX-License-Identifier: GPL-3.0-or-later
//
// See device_core.hpp for why this file has no JUCE in it.

#include "juce/device_core.hpp"
#include "adi/audio/floating_point_control.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace adi::device {

OpenResult DeviceCore::open(engine::BlockProcessor& proc, double sampleRate,
                            std::int32_t requested, std::int32_t granted) {
    OpenResult r;
    r.requested = requested;
    r.granted = granted;
    r.sampleRate = sampleRate;

    if (granted <= 0) {
        r.error = "driver granted a block size of zero or less";
        return r;
    }
    if (!std::isfinite(sampleRate) || sampleRate <= 0.0) {
        r.error = "driver granted a sample rate of zero or less";
        return r;
    }

    // Anything already running is released first. Preparing a second time over
    // a live stream would leak whatever the first prepare allocated.
    if (open_) close();

    proc_ = &proc;
    sampleRate_ = sampleRate;
    granted_ = granted;
    requested_ = requested;
    streamTime_ = 0;
    callbacks_ = 0;
    oversize_ = 0;
    reconfigs_ = 0;
    resetCallbackTiming();

    // GRANTED, not requested. The whole of ADR-0049 is this argument.
    proc_->prepare(sampleRate_, granted_);
    open_ = true;
    r.opened = true;
    return r;
}

OpenResult DeviceCore::changeBlockSize(double sampleRate, std::int32_t requested,
                                       std::int32_t granted) {
    OpenResult r;
    r.requested = requested;
    r.granted = granted;
    r.sampleRate = sampleRate;

    if (!open_ || proc_ == nullptr) {
        r.error = "no open stream to reconfigure";
        return r;
    }
    if (granted <= 0) {
        r.error = "driver granted a block size of zero or less";
        return r;
    }
    if (!std::isfinite(sampleRate) || sampleRate <= 0.0) {
        r.error = "driver granted a sample rate of zero or less";
        return r;
    }

    // The processor is re-prepared, NOT replaced. Everything it represents --
    // the project, the graph, the undo history -- survives, which is the whole
    // requirement: someone moving from 4096 for playback to 256 to overdub must
    // not lose their session to do it.
    //
    // streamTime_ is deliberately NOT reset. The driver's own frame counter
    // starts again at zero after a restart, and a transport following that
    // would jump backwards mid-session.
    proc_->prepare(sampleRate, granted);

    sampleRate_ = sampleRate;
    granted_ = granted;
    requested_ = requested;
    ++reconfigs_;
    resetCallbackTiming();

    r.opened = true;
    return r;
}

void DeviceCore::close() {
    // Guarded rather than unconditional: `release` may be called without a
    // preceding `prepare` (process.hpp), and a device that failed to open takes
    // exactly that path -- but calling it twice for one prepare would be a
    // different bug, and the counters in SilenceProcessor would show it.
    if (proc_ != nullptr) proc_->release();
    proc_ = nullptr;
    open_ = false;
    granted_ = 0;
    requested_ = 0;
    sampleRate_ = 0.0;
}

bool DeviceCore::setProcessor(engine::BlockProcessor& next) {
    if (!open_) return false;
    proc_ = &next;
    return true;
}

void DeviceCore::resetCallbackTiming() noexcept {
    previousHostTimeNs_.reset();
    previousFrames_ = 0;
    previousXruns_ = -1;
}

void DeviceCore::dropFrames(std::int32_t frames) noexcept {
    frames = static_cast<std::int32_t>(std::min<std::int64_t>(frames,
        std::numeric_limits<std::int64_t>::max() - streamTime_));
    if (frames > 0) {
        proc_->processDropout(streamTime_, frames);
        streamTime_ += frames;
    }
}

void DeviceCore::process(float* const* out, std::int32_t numOut,
                         const float* const* in, std::int32_t numIn,
                         std::int32_t frames, engine::OutputChannelMap outputs, CallbackTiming timing) noexcept {
    // Silence first, unconditionally, before any early return below. A callback
    // that returns without writing hands the driver whatever was in that memory
    // -- which on a first callback is uninitialised and on a later one is the
    // previous block, repeated. Both reach the monitors.
    auto silence = [&]() noexcept {
        for (std::int32_t c = 0; c < numOut; ++c) {
            float* dst = (out != nullptr) ? out[c] : nullptr;
            if (dst == nullptr) continue;
            for (std::int32_t i = 0; i < frames; ++i) dst[i] = 0.0f;
        }
    };

    if (frames <= 0) return;
    if (!open_ || proc_ == nullptr) { silence(); return; }

    // Hardware first-frame timestamps are independent of callback delivery.
    // A counter without that clock supplies evidence, never a sample count.
    const bool positionedInput = timing.inputLoss.size() == static_cast<std::size_t>(frames);
    const bool countedLoss = !positionedInput && previousXruns_ >= 0 && timing.xrunCount > previousXruns_;
    bool unmeasured = countedLoss;
    if (previousFrames_ > 0 && timing.skippedFrames > 0) {
        dropFrames(timing.skippedFrames);
        unmeasured = false;
    } else if (previousHostTimeNs_ && timing.hostTimeNs && *timing.hostTimeNs > *previousHostTimeNs_) {
        const auto elapsed = *timing.hostTimeNs - *previousHostTimeNs_;
        const auto samples = static_cast<double>(elapsed) * sampleRate_ * 1e-9;
        const auto rounded = std::round(samples);
        // Nominal sample rate and host time can drift apart. Require separate
        // evidence of loss and enough margin to identify one integer count.
        constexpr double rateMargin = 0.0005;
        const auto uncertainty = std::abs(samples - rounded) + samples * rateMargin;
        if (countedLoss && rounded > previousFrames_ && rounded <= std::numeric_limits<std::int32_t>::max() &&
            uncertainty < 0.5) {
            dropFrames(static_cast<std::int32_t>(rounded) - previousFrames_);
            unmeasured = false;
        } else if (!positionedInput && samples >= previousFrames_ + std::max(2.0, previousFrames_ * 0.01)) {
            // A conspicuously long hardware interval can flag an interruption
            // without telling us how many input frames it lost.
            unmeasured = true;
        }
    }
    previousHostTimeNs_ = timing.hostTimeNs;
    previousFrames_ = frames;
    previousXruns_ = timing.xrunCount;

    // The overrun ADR-0049 exists to prevent. The processor allocated for
    // `granted_`; a driver handing over more than that has changed its block
    // size without telling us, and processing it would write past every buffer
    // the processor owns. Refuse loudly in the counter, silently in the audio.
    if (frames > granted_) {
        ++oversize_;
        silence();
        dropFrames(frames);
        return;
    }
    if (streamTime_ > std::numeric_limits<std::int64_t>::max() - frames) {
        silence();
        return;
    }

    engine::AudioIo io;
    io.out = out;
    io.in = in;
    io.numOut = numOut;
    io.numIn = numIn;
    io.frames = frames;
    io.streamTimeSamples = streamTime_;
    io.outputChannels = outputs;
    if (positionedInput)
        io.inputLoss = {timing.inputLoss, streamTime_};
    io.unmeasuredInputGap = unmeasured;

    const audio::ScopedFlushDenormals flush;
    proc_->process(io);

    streamTime_ += frames;
    ++callbacks_;
}

}  // namespace adi::device
