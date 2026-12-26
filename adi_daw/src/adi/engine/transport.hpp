// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <optional>
namespace adi::engine {
// Driver feedback for the recording lead-in. The bar is negative during
// count-in, with one-based beat and sixteenth fields. Zero means inactive.
struct CountInPosition {
    int bar = 0, beat = 0, sixteenth = 0;
    bool operator==(const CountInPosition&) const = default;
};
enum class RecordingPunch : std::uint8_t { Within, Before, After };
struct RecordingPunchWindow {
    struct Boundary {
        std::int64_t sample, tick;
        friend bool operator==(const Boundary&,const Boundary&)=default;
    };
    std::optional<Boundary> in, out;
    [[nodiscard]] bool active()const noexcept{return in.has_value() || out.has_value();}
    friend bool operator==(const RecordingPunchWindow&,const RecordingPunchWindow&)=default;
};

// The loop as a transport's stream history sees it: the position, the bounds and the first
// wrap. At namespace scope so that a Transport member can be brace-initialised (clang).
struct TransportLaps {
    std::int64_t position = 0, begin = 0, end = 0, streamed = 0, first = -1;
    bool looping = false;
};

// Single driver-thread state. Commands execute BETWEEN callbacks (or with the
// driver stopped). A UI must marshal commands to that driver, never mutate this
// concurrently. Nodes read the same block origin; Session advances it once.
class Transport {
public:
  // Live Sessions install their process-wide playback gate when they load.
  // Stand-alone and offline clocks have no gate.
  void setPlaybackBlocker(bool (*blocker)() noexcept) noexcept { playbackBlocker_ = blocker; }
  void play(bool enabled = true) noexcept {
      if (enabled && playbackBlocker_ && playbackBlocker_()) return;
      if (!enabled)
          playbackEnd_ = -1;
      if (playing_ != enabled || countInLeft_ > 0) {
          countInLeft_ = 0;
          playing_ = enabled;
          if (enabled)
              streamed_ = 0;
          firstWrap_ = -1;
          retimedLeadInWrap_ = -1;
          forgetEdits();
          ++revision_;
      }
  }
  /// Driver-only lead-in: hold the located timeline, then start at the exact
  /// frame boundary. Stop/play/locate cancel it. No authored timeline is negative.
  void countIn(std::int64_t frames) noexcept;
  [[nodiscard]] std::int64_t countInRemaining() const noexcept { return countInLeft_; }
  [[nodiscard]] std::int64_t countInElapsed() const noexcept {
      return countInTotal_ - countInLeft_;
  }
    void locate(std::int64_t sample) noexcept;
    void loop(std::int64_t begin, std::int64_t end, bool enabled = true) noexcept;
    /// Driver-only clock projection of the same authored loop. Preserve play
    /// revision and elapsed stream history; shortened bounds can cause a real
    /// wrap, exactly as advancing through the loop end would.
    void retimeLoop(std::int64_t begin, std::int64_t end, bool enabled = true) noexcept;
    /// An authored Loop switch or brace edit (SC-685). Stopped, it is loop(). Playing, the
    /// position stays, so the play revision and stream history stay too: nothing is heard.
    /// The laps played before the edit are kept for delayed readers.
    void editLoop(std::int64_t begin, std::int64_t end, bool enabled = true) noexcept;
    // A one-shot selection follows the linear timeline while the authored loop stays in place.
    void setPlaybackEnd(std::int64_t sample) noexcept { playbackEnd_ = sample > position_ ? sample : -1; }
    [[nodiscard]] std::int64_t playbackRemaining() const noexcept {
        return playbackEnd_ < 0 ? 0 : playbackEnd_ - position_;
    }
    /// A configured brace applies only until its half-open End. Starting at
    /// or past End keeps playing forward until a locate or a brace edit.
    [[nodiscard]] bool looping() const noexcept { return loopEnabled_ && playbackEnd_ < 0 && position_ < end_; }
    [[nodiscard]] std::int64_t loopBegin() const noexcept { return begin_; }
    [[nodiscard]] std::int64_t loopEnd() const noexcept { return end_; }
    [[nodiscard]] bool playing() const noexcept { return playing_; }
    [[nodiscard]] std::int64_t position() const noexcept { return position_; }
    [[nodiscard]] std::int64_t sampleAt(std::int64_t offset) const noexcept;
    /// Timeline heard after a compensated output delay. Negative means the
    /// post-seek/start pipeline has not filled. Accounts for prior loop wraps.
    [[nodiscard]] std::int64_t delayedSample(std::int32_t offset,std::int32_t delay) const noexcept;
    /// Clock at a device's audio input, including negative preroll before song
    /// zero. Unlike delayedSample, it describes time even before audio arrives.
    [[nodiscard]] std::int64_t inputSample(std::int32_t offset, std::int32_t arrival) const noexcept;
    [[nodiscard]] std::int32_t inputContiguousFrames(std::int64_t sample, std::int32_t count) const noexcept;
    /// Consecutive frames from inputSample(offset, arrival) before that timeline jumps,
    /// including a wrap of laps played before an editLoop (SC-685).
    [[nodiscard]] std::int32_t inputContiguousFrames(std::int32_t offset, std::int32_t arrival,
                                                     std::int32_t count) const noexcept;
    /// Consecutive frames from delayedSample(offset, delay) before that timeline jumps,
    /// including a wrap of the laps played before an editLoop.
    [[nodiscard]] std::int32_t delayedContiguousFrames(std::int32_t offset, std::int32_t delay,
                                                       std::int32_t count) const noexcept;
    // Number of consecutive timeline samples before the next wrap. Used to
    // request ranges without walking every sample of the read-ahead horizon.
    [[nodiscard]] std::int64_t contiguousFrames(std::int64_t offset, std::int64_t count) const noexcept;
    void advance(std::int32_t frames) noexcept;
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }
    /// Timeline frames advanced since this run started (play, locate, loop or
    /// the end of a count-in); saturates rather than wrapping.
    [[nodiscard]] std::int64_t streamedFrames() const noexcept { return streamed_; }
    /// Frames of this run a delayed reader can look back on. Equal to streamedFrames()
    /// unless editLoop had to forget laps from before an earlier edit.
    [[nodiscard]] std::int64_t historyFrames() const noexcept { return streamed_ - historyStart_; }
private:
    using Laps = TransportLaps;
    struct PriorEra {
        Laps laps{};
        std::int64_t eraStart = 0;
    };
    static constexpr std::size_t kMaxPriorEras = 16;
    [[nodiscard]] Laps laps() const noexcept;
    [[nodiscard]] static std::int64_t lapsBehind(const Laps&, std::int64_t behind) noexcept;
    [[nodiscard]] const PriorEra& priorAt(std::size_t index) const noexcept {
        return prior_[(priorHead_ + index) % kMaxPriorEras];
    }
    void forgetEdits() noexcept { priorHead_ = 0; priorCount_ = 0; historyStart_ = 0; }
    [[nodiscard]] std::int64_t sampleBehind(std::int64_t behind) const noexcept;
    [[nodiscard]] std::int32_t contiguousFromBehind(std::int64_t behind, std::int32_t count) const noexcept;
    std::int64_t position_ = 0, begin_ = 0, end_ = 0;
    std::uint64_t revision_ = 0;
    bool playing_ = false, loopEnabled_ = false;
    std::int64_t streamed_ = 0;
    std::int64_t firstWrap_ = -1; ///< stream offset of this run's first wrap
    std::int64_t retimedLeadInWrap_ = -1; ///< first wrap after a newly projected lead-in
    std::array<PriorEra, kMaxPriorEras> prior_{}; ///< laps before recent post-wrap loop edits
    std::size_t priorHead_ = 0, priorCount_ = 0;
    std::int64_t historyStart_ = 0; ///< stream offset before which history is forgotten
    std::int64_t countInTotal_ = 0, countInLeft_ = 0;
    bool (*playbackBlocker_)() noexcept = nullptr;
    std::int64_t playbackEnd_ = -1;
};
}
