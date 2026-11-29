// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/media/peaks.hpp"
#include "adi/ops.hpp"
#include "juce/pd_samples.hpp"
#include <span>
namespace adi::device {
inline constexpr char kPresetSampleStateHint[] = "adi.device-preset/embedded-sample";
inline constexpr char kOneShotSlicesRole[] = "slices";
inline constexpr char kOneShotWarpRole[] = "warp";
inline constexpr std::size_t kOneShotSlicesMaxBytes = 1024;
inline constexpr std::size_t builtinSampleMaxFrames=8u*1024u*1024u;
/// Whether a source of this many frames and channels fits a built-in's sample
/// state: its float backup holds at most builtinSampleMaxFrames values, which
/// both restore and the host's 40 MiB state limit accept. A stereo source
/// therefore holds at most 4M frames (DEV-21).
[[nodiscard]] constexpr bool builtinSampleStateFits(std::uint64_t frames,unsigned channels) noexcept {
    return channels>0 && frames>0 && frames<=builtinSampleMaxFrames/channels;
}
struct BuiltinSampleInfo {
    std::string uid,mediaHash;
    std::int32_t slot=0;
    bool empty=true;
};
struct OneShotSlices {
    std::string mediaHash;
    std::vector<std::size_t> frames;
    std::vector<std::size_t> transientFrames{};
    bool operator==(const OneShotSlices&) const = default;
};
struct OneShotWarp {
    std::string mediaHash;
    std::int64_t sourceStart = 0, sourceLength = 0;
    std::vector<std::uint8_t> encoded;
    bool operator==(const OneShotWarp&) const = default;
};
inline constexpr std::size_t kOneShotWarpMaxBytes = 16'001'024;
[[nodiscard]] Payload writeOneShotSlices(const OneShotSlices&);
[[nodiscard]] OneShotSlices readOneShotSlices(const Payload&);
[[nodiscard]] Payload writeOneShotWarp(const OneShotWarp&);
[[nodiscard]] OneShotWarp readOneShotWarp(const Payload&);
[[nodiscard]] Payload emptyBuiltinSample(std::string_view uid,std::int32_t slot);
// Off-thread only. Serialized source backup allows re-preparation at another
// engine rate without the original file. No media bytes enter an op payload.
[[nodiscard]] Payload captureBuiltinSample(std::string_view uid,std::int32_t slot,
    const std::filesystem::path& source,const std::filesystem::path& playable,double rate);
[[nodiscard]] BuiltinSampleInfo inspectBuiltinSample(const Payload&);
// Preview the original-rate backup in a portable, fileless sample preset off the owner thread.
[[nodiscard]] media::PeakResult buildBuiltinSamplePeaks(const Payload&, std::stop_token);
[[nodiscard]] std::unique_ptr<PdSampleBuffer> restoreBuiltinSample(
    const Payload&,double rate,const OneShotSlices* slices=nullptr,const OneShotWarp* warp=nullptr);
}
