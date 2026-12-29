// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/engine/transport.hpp"
#include <algorithm>
#include <limits>
namespace adi::engine {
void Transport::locate(std::int64_t sample) noexcept {
    countInLeft_ = 0;
    playbackEnd_ = -1;
    position_ = std::max<std::int64_t>(0, sample);
    streamed_ = 0;
    firstWrap_ = -1;
    retimedLeadInWrap_ = -1;
    forgetEdits();
    ++revision_;
}
void Transport::loop(std::int64_t begin, std::int64_t end, bool enabled) noexcept {
    ++revision_;
    streamed_ = 0;
    firstWrap_ = -1;
    retimedLeadInWrap_ = -1;
    forgetEdits();
    begin_ = std::max<std::int64_t>(0, begin); end_ = end;
    loopEnabled_ = enabled && end_ > begin_;
}
void Transport::retimeLoop(std::int64_t begin, std::int64_t end, bool enabled) noexcept {
    const bool wasLooping = playing_ && looping();
    begin_ = std::max<std::int64_t>(0, begin);
    end_ = end;
    loopEnabled_ = enabled && end_ > begin_;
    const bool approachingNewWrap = retimedLeadInWrap_ > streamed_;
    if (wasLooping && loopEnabled_ && position_ >= end_) {
        // A shortened loop can fold an already-rendered region. Its first
        // crossing lies at the new End, before the current folded phase.
        const auto crossing = streamed_ - std::min(streamed_, position_ - end_);
        if (firstWrap_ < 0) firstWrap_ = crossing;
        if (approachingNewWrap) retimedLeadInWrap_ = crossing;
        position_ = begin_ + (position_ - begin_) % (end_ - begin_);
    } else if (looping() && (approachingNewWrap || (firstWrap_ >= 0 && position_ < begin_))) {
        // Moving Begin ahead leaves a linear run through the new window.
        // Crossing Begin alone must not turn delayed lead-in into a lap.
        retimedLeadInWrap_ = streamed_ + std::min(end_ - position_,
                            std::numeric_limits<std::int64_t>::max() - streamed_);
    }
}
void Transport::editLoop(std::int64_t begin, std::int64_t end, bool enabled) noexcept {
    if (!playing_) {
        loop(begin, end, enabled);
        return;
    }
    // SC-685: the playhead does not move, so the play revision and the stream stay. Keep a
    // fixed-capacity ring of recent post-wrap eras so delayed readers survive multiple loop
    // edits within one latency window without allocating; only evict when the ring is full.
    if (const auto played = laps(); played.looping && played.first >= 0 && played.first <= streamed_) {
        if (priorCount_ == kMaxPriorEras) {
            historyStart_ = prior_[priorHead_].eraStart;
            priorHead_ = (priorHead_ + 1) % kMaxPriorEras;
            --priorCount_;
        }
        const std::size_t slot = (priorHead_ + priorCount_) % kMaxPriorEras;
        prior_[slot] = PriorEra{played, streamed_};
        ++priorCount_;
    }
    firstWrap_ = -1;
    retimedLeadInWrap_ = -1;
    begin_ = std::max<std::int64_t>(0, begin);
    end_ = end;
    loopEnabled_ = enabled && end_ > begin_;
}
std::int64_t Transport::delayedSample(std::int32_t offset,std::int32_t delay) const noexcept {
    const auto behind = static_cast<std::int64_t>(std::max(0, delay)) - std::max(0, offset);
    if (behind > streamed_ - historyStart_) return -1;
    return std::max<std::int64_t>(-1, sampleBehind(behind));
}
std::int32_t Transport::contiguousFromBehind(std::int64_t behind, std::int32_t count) const noexcept {
    if (!playing_ || count <= 0)
        return count;
    std::int32_t walked = 0;
    while (walked < count) {
        const auto b = behind - walked;
        const auto rem = count - walked;
        if (b <= 0) {
            const auto run = contiguousFrames(-b, rem);
            return walked + static_cast<std::int32_t>(run);
        }
        // Locate the era covering stream time (streamed_ - b).
        Laps era = laps();
        std::int64_t localBehind = b;
        for (std::size_t idx = priorCount_; idx > 0; --idx) {
            const auto& entry = priorAt(idx - 1);
            const auto sinceEra = streamed_ - entry.eraStart;
            if (b > sinceEra) {
                if (idx > 1 && b > streamed_ - priorAt(idx - 2).eraStart)
                    continue;
                era = entry.laps;
                localBehind = b - sinceEra;
                break;
            }
        }
        // Check whether a wrap occurred inside this era at or before its end (era.streamed).
        if (era.looping && era.first >= 0 && era.first <= era.streamed && era.end > era.begin) {
            const auto localTime = era.streamed - localBehind;
            std::int64_t toWrap = 0;
            if (localTime < era.first) {
                toWrap = era.first - localTime;
            } else {
                const auto length = era.end - era.begin;
                toWrap = length - ((localTime - era.first) % length);
            }
            if (toWrap <= localBehind) {
                if (toWrap <= rem)
                    return walked + static_cast<std::int32_t>(toWrap);
                return count;
            }
        }
        // No wrap before the end of this era: timeline is linear up to eraEnd (editLoop never jumps position).
        const auto step = std::min<std::int64_t>(rem, localBehind);
        walked += static_cast<std::int32_t>(step);
    }
    return count;
}
std::int32_t Transport::delayedContiguousFrames(std::int32_t offset, std::int32_t delay,
                                                std::int32_t count) const noexcept {
    const auto sample = delayedSample(offset, delay);
    if (sample < 0)
        return inputContiguousFrames(sample, count);
    const auto behind = static_cast<std::int64_t>(std::max(0, delay)) - std::max(0, offset);
    return contiguousFromBehind(behind, count);
}
std::int64_t Transport::inputSample(std::int32_t offset, std::int32_t arrival) const noexcept {
    return sampleBehind(static_cast<std::int64_t>(arrival) - (playing_ ? offset : 0));
}
Transport::Laps Transport::laps() const noexcept {
    return {sampleAt(0), begin_, end_, streamed_,
            retimedLeadInWrap_ >= 0 ? retimedLeadInWrap_ : firstWrap_, looping()};
}
std::int64_t Transport::lapsBehind(const Laps& history, std::int64_t behind) noexcept {
    const auto current = history.position;
    const auto first = history.first;
    if (!history.looping || first < 0 || first > history.streamed || current < history.begin)
        return current - behind;

    const auto sinceFirstWrap = history.streamed - first;
    if (behind > sinceFirstWrap)
        return history.end - (behind - sinceFirstWrap);
    const auto length = history.end - history.begin;
    const auto phase = current - history.begin;
    const auto back = behind % length;
    return history.begin + (phase >= back ? phase - back : length - (back - phase));
}
std::int64_t Transport::sampleBehind(std::int64_t behind) const noexcept {
    if (behind <= 0)
        return sampleAt(-behind);
    for (std::size_t idx = priorCount_; idx > 0; --idx) {
        const auto& entry = priorAt(idx - 1);
        const auto sinceEra = streamed_ - entry.eraStart;
        if (behind > sinceEra) {
            if (idx > 1 && behind > streamed_ - priorAt(idx - 2).eraStart)
                continue;
            return lapsBehind(entry.laps, behind - sinceEra);
        }
    }
    return lapsBehind(laps(), behind);
}
std::int32_t Transport::inputContiguousFrames(std::int64_t sample, std::int32_t count) const noexcept {
    if (!playing_ || !looping() || sample < end_ - count)
        return count;
    return static_cast<std::int32_t>(end_ - sample);
}
std::int32_t Transport::inputContiguousFrames(std::int32_t offset, std::int32_t arrival,
                                              std::int32_t count) const noexcept {
    return contiguousFromBehind(static_cast<std::int64_t>(arrival) - (playing_ ? offset : 0), count);
}
std::int64_t Transport::sampleAt(std::int64_t offset) const noexcept {
    offset = std::max<std::int64_t>(0, offset);
    if (looping()) {
        const auto until = end_ - position_;
        if (offset >= until) return begin_ + (offset - until) % (end_ - begin_);
    }
    return position_ + std::min(offset, std::numeric_limits<std::int64_t>::max() - position_);
}
std::int64_t Transport::contiguousFrames(std::int64_t offset, std::int64_t count) const noexcept {
    count = std::max<std::int64_t>(0, count);
    return looping() ? std::min(count, end_ - sampleAt(offset)) : count;
}
void Transport::countIn(std::int64_t frames) noexcept {
    if (playbackBlocker_ && playbackBlocker_()) return;
    playbackEnd_ = -1;
    countInTotal_ = countInLeft_ = std::max<std::int64_t>(0, frames);
    playing_ = countInLeft_ == 0;
    streamed_ = 0;
    firstWrap_ = -1;
    retimedLeadInWrap_ = -1;
    forgetEdits();
    ++revision_;
}
void Transport::advance(std::int32_t frames) noexcept {
    if (frames > 0 && countInLeft_ > 0) {
        const auto consumed = std::min<std::int64_t>(frames, countInLeft_);
        countInLeft_ -= consumed;
        frames -= static_cast<std::int32_t>(consumed);
        if (countInLeft_ > 0)
            return;
        playing_ = true;
        streamed_ = 0;
        firstWrap_ = -1;
        retimedLeadInWrap_ = -1;
        forgetEdits();
        ++revision_;
    }
    if (playing_ && frames > 0) {
        if (const auto remaining = playbackRemaining(); remaining > 0 && frames >= remaining) {
            position_ = playbackEnd_;
            streamed_ += std::min(remaining, std::numeric_limits<std::int64_t>::max() - streamed_);
            play(false);
            return;
        }
        if (looping() && firstWrap_ < 0) {
            const auto toWrap = end_ - position_;
            if (frames >= toWrap)
                firstWrap_ = streamed_ + std::min(toWrap,
                                                std::numeric_limits<std::int64_t>::max() - streamed_);
        }
        position_ = sampleAt(frames);
        streamed_+=std::min<std::int64_t>(frames,std::numeric_limits<std::int64_t>::max()-streamed_);
    }
}
}
