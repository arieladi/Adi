// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/audio/warp.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/engine/process.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace adi::engine {
class LaunchPagedAudio;
class LaunchWarpSource;
class WarpArrangementClock;
class WarpClipPlayer;
struct LaunchPcmPlacement;

inline constexpr std::size_t kMaximumLaunchWarpCueWraps = 4;

struct LaunchWarpPosition {
    std::int64_t frame = 0;
    std::int64_t anchorTick = 0;
    std::int64_t anchorSourceTick = 0;
};

struct LaunchWarpMedia {
    std::shared_ptr<const WarpArrangementClock> clock;
    audio::WarpRenderPlan plan;
    std::vector<WarpMarker> markers;
    std::uint32_t sourceRate = 0;
    std::uint16_t sourceChannels = 0;
    int channelMode = 0;
    float gain = 1;
    std::int64_t endTick = 0;
};

/// Prepared audio in the driver's sample rate. Its zero frame is associated
/// with one local clip tick. The owner prepares media and decides its budget
/// before giving it to the driver. A Warp plan projects onto a fixed tempo
/// using the same worker stretcher as Arrangement clips.
class LaunchAudioClip {
public:
    static LaunchAudioClip read(std::int64_t clip, std::int64_t firstTick,
                                const std::filesystem::path& pcm, std::uint32_t driverRate,
                                std::uint64_t byteBudget, std::stop_token = {});
    static LaunchAudioClip stretch(std::int64_t clip, std::int64_t firstTick,
                                   const audio::WarpRenderPlan& plan, std::uint64_t byteBudget,
                                   std::stop_token = {});
    /// Own interleaved output from the ordinary clip reader's source clock.
    static LaunchAudioClip fromSamples(std::int64_t clip, std::uint32_t driverRate,
                                       std::uint16_t channels, std::vector<float>, bool directPcm = false);
    static LaunchAudioClip fromPages(std::int64_t clip, std::uint32_t driverRate,
                                    std::uint16_t channels, std::uint64_t frames,
                                    std::shared_ptr<LaunchPagedAudio>, bool legacyRaw = false);
    /// An owner-prepared native Warp voice over a bounded resident source window.
    static LaunchAudioClip fromWarp(std::int64_t clip, std::uint16_t channels,
                                   std::uint64_t referenceFrames, LaunchWarpMedia,
                                   std::vector<float> source);
    static LaunchAudioClip fromPagedWarp(std::int64_t clip, std::uint32_t rate, std::uint16_t channels,
                                        std::uint64_t referenceFrames, std::shared_ptr<LaunchWarpSource>);

    [[nodiscard]] std::int64_t clip() const noexcept { return clip_; }
    [[nodiscard]] std::uint32_t rate() const noexcept { return rate_; }
    [[nodiscard]] bool stereoOutput() const noexcept { return channels_ == 2; }
    [[nodiscard]] bool legacyRaw() const noexcept { return legacyRaw_; }
    [[nodiscard]] std::uint64_t frames() const noexcept {
        return pages_ || followsTempo() ? renderedFrames_ : residentSamples().size() / channels_;
    }
    [[nodiscard]] std::uint64_t bytes() const noexcept { return residentSamples().size() * sizeof(float); }
    [[nodiscard]] const std::vector<float>* residentRawPcm() const noexcept { return residentRaw_.get(); }
    [[nodiscard]] bool matchesResidentRaw(std::uint32_t rate, std::uint16_t channels, std::uint64_t frames) const noexcept {
        return residentRaw_ && rate_ == rate && channels_ == channels && this->frames() == frames;
    }
    void shareWholeResidentRaw(); // owner only
    [[nodiscard]] std::int64_t frameForTick(std::int64_t tick, double bpm) const noexcept;
    [[nodiscard]] static std::int64_t frameForTick(std::int64_t tick, double bpm, std::uint32_t rate,
                                                  std::int64_t firstTick = 0) noexcept;
    [[nodiscard]] std::int64_t tickForFrame(std::int64_t frame, double bpm) const noexcept;
    [[nodiscard]] float sample(std::int64_t frame, std::int32_t channel) const noexcept;
    [[nodiscard]] LaunchPagedAudio* pageReader() const noexcept { return pages_.get(); }
    struct LegacyAperture {
        std::int64_t preparedEndFrame;
        bool followProjectEnd;
    };
    // Bank geometry is independent of the shared raw reader and its extent.
    void setLegacyAperture(LegacyAperture aperture) noexcept { legacyAperture_ = aperture; }
    [[nodiscard]] std::optional<LegacyAperture> legacyAperture() const noexcept { return legacyAperture_; }
    struct LegacyPageIdentity {};
    using LegacyPageSource = std::shared_ptr<const LegacyPageIdentity>;
    void setLegacyPageSource(LegacyPageSource source) noexcept { legacyPageSource_ = std::move(source); }
    [[nodiscard]] const LegacyPageSource& legacyPageSource() const noexcept { return legacyPageSource_; }
    [[nodiscard]] std::optional<LaunchAudioClip> shareRawPages() const {
        if (!pages_ || followsTempo() || latencySamples() != 0) return std::nullopt;
        return fromPages(clip_,rate_,channels_,renderedFrames_,pages_,legacyRaw_);
    }
    [[nodiscard]] std::optional<LaunchAudioClip> shareWarpPages() const {
        if (!pagedWarp_) return std::nullopt;
        return fromPagedWarp(clip_,rate_,channels_,renderedFrames_,pagedWarp_);
    }
    [[nodiscard]] std::int32_t latencySamples() const noexcept;
    [[nodiscard]] bool allWorkerPhasesPrimed() const noexcept;
    [[nodiscard]] bool usesPages() const noexcept { return pages_ || pagedWarp_; }
    [[nodiscard]] bool followsTempo() const noexcept { return warp_ || pagedWarp_; }
    [[nodiscard]] bool allWarpPhasesPrimed() const noexcept;
    [[nodiscard]] LaunchWarpSource* warpPageReader() const noexcept { return pagedWarp_.get(); }
    [[nodiscard]] const WarpClipPlayer* warpPlayer() const noexcept;
    void prefetchWarp(LaunchWarpPosition, std::span<const LaunchWarpPosition> wraps = {},
                      std::int32_t demandFrames = 0) const noexcept;
    void prefetchWarp(LaunchWarpPosition, std::span<const LaunchWarpPosition> wraps,
                      std::int32_t demandFrames, const LaunchWarpPosition* stopTail) const noexcept;
    [[nodiscard]] bool reserveWarpCue(LaunchWarpPosition, std::int32_t frames,
                                      std::span<const LaunchWarpPosition> wraps = {},
                                      bool endAtFirstWrap = false) const noexcept;
    // Returns false for a regular PCM backend and lets the fixed render proceed.
    bool renderWarp(const AudioIo&, std::int32_t offset, std::int32_t frames,
                    LaunchWarpPosition, double gain, std::int64_t fadeElapsed,
                    bool tail = false) const noexcept;
    bool renderWarp(const AudioIo&,std::int32_t offset,std::int32_t frames,LaunchWarpPosition,
                    double gain,std::int64_t fadeElapsed,bool tail,const LaunchPcmPlacement*) const noexcept;
    // Observe paged, ordinary stereo at its placed End before any launch gain.
    bool renderWarp(const AudioIo&,std::int32_t offset,std::int32_t frames,LaunchWarpPosition,
                    double gain,std::int64_t fadeElapsed,bool tail,const LaunchPcmPlacement*,
                    std::optional<std::array<float,2>>* terminal) const noexcept;
    [[nodiscard]] bool hasDirectPcm() const noexcept { return directPcm_; }
    [[nodiscard]] bool sameResidentSourceShape(const LaunchAudioClip& other) const noexcept {
        return !usesPages() && !other.usesPages() && !followsTempo() && !other.followsTempo() &&
            clip_ == other.clip_ && firstTick_ == other.firstTick_ && rate_ == other.rate_ &&
            channels_ == other.channels_ && frames() == other.frames();
    }

private:
    struct Warp;
    LaunchAudioClip(std::int64_t clip, std::int64_t firstTick, std::uint32_t rate,
                    std::uint16_t channels, std::vector<float> samples);
    [[nodiscard]] const std::vector<float>& residentSamples() const noexcept {
        return residentRaw_ ? *residentRaw_ : samples_;
    }

    std::int64_t clip_;
    std::int64_t firstTick_;
    std::uint32_t rate_;
    std::uint16_t channels_;
    bool directPcm_ = false;
    std::vector<float> samples_;
    std::shared_ptr<LaunchPagedAudio> pages_;
    std::shared_ptr<const Warp> warp_;
    std::shared_ptr<LaunchWarpSource> pagedWarp_;
    std::uint64_t renderedFrames_ = 0;
    bool legacyRaw_ = false;
    std::optional<LegacyAperture> legacyAperture_;
    std::shared_ptr<const std::vector<float>> residentRaw_;
    LegacyPageSource legacyPageSource_;
};

/// Replace a half-open region of a track's source buffer with an active slot
/// or silence. The host calls this only for non-Arrangement launch sections.
/// Buffer and PCM ownership stays with the host. Rendering is callback-safe.
/// Supply the elapsed run frames to apply the clip's launch-in Fade.
/// A driver-sliced live region reads native source frames without the authored page loop.
void renderLaunchAudio(const AudioIo&, std::int32_t offset, std::int32_t frames,
                       const LaunchAudioClip*, std::int64_t firstFrame, float velocity,
                       std::int64_t fadeElapsedFrames = -1, LaunchWarpPosition = {},
                       std::int64_t sourceEndFrame = -1, bool useAuthoredLoop = true) noexcept;

/// Duration of the provisionally measured Session launch-edge fade.
[[nodiscard]] std::int64_t launchFadeFrames(std::uint32_t sampleRate) noexcept;

/// Add the outgoing clip's continuation, with the complementary fade law.
/// Hold the final frame of the outgoing audible window once it ends. The
/// incoming clip or Arrangement already owns the buffer.
void mixLaunchAudioTail(const AudioIo&, std::int32_t offset, std::int32_t frames,
                        const LaunchAudioClip&, std::int64_t firstFrame, float velocity,
                        std::int64_t fadeElapsedFrames, std::int64_t fadeInFramesAtStop = -1,
                        LaunchWarpPosition = {}, std::int64_t sourceEndFrame = -1,
                        const std::array<float,2>* heldEndpoint = nullptr) noexcept;

} // namespace adi::engine
