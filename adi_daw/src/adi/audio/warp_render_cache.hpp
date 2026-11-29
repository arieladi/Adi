// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/audio/warp.hpp"
#include "adi/media/publish_file.hpp"

#include <array>

namespace adi::media {
class AnalysisCache;
}

namespace adi::audio {

// The natural terminal maps to the forward start. Its visible frames and
// one 4,096-frame R3 history window fit two vendor input blocks.
inline constexpr std::uint32_t kReverseTerminalFrames = 4096;

struct ReverseTerminalSpan {
    std::uint64_t sourceStart, sourceFrames, outputFrames, first;
    std::uint32_t frames, pageFrames;
    WarpMode mode;
    friend bool operator==(const ReverseTerminalSpan&, const ReverseTerminalSpan&) = default;
};

[[nodiscard]] std::optional<ReverseTerminalSpan> reverseTerminalSpan(const WarpRenderPlan&,
    std::uint32_t sourceRate, std::uint16_t channels, std::uint64_t first, std::uint64_t frames) noexcept;
[[nodiscard]] std::optional<ReverseTerminalSpan> reverseTerminalSpan(const WarpRenderPlan&,
    std::uint32_t sourceRate, std::uint16_t channels, std::uint64_t first, std::uint64_t frames,
    std::optional<WarpInputChannel> selectedChannel) noexcept;

struct ReverseTerminalRequest {
    std::filesystem::path source;
    media::FileRevision revision;
    ReverseTerminalSpan span;
    std::optional<WarpInputChannel> selectedChannel{};
    friend bool operator==(const ReverseTerminalRequest&, const ReverseTerminalRequest&) = default;
};

using ReverseTerminalPcm = std::array<float, 2 * kReverseTerminalFrames>;

class ReverseTerminalTask {
public:
    ~ReverseTerminalTask();
    ReverseTerminalTask(const ReverseTerminalTask&) = delete;
    ReverseTerminalTask& operator=(const ReverseTerminalTask&) = delete;
    // Owner only. The returned PCM remains valid while this handle is held.
    [[nodiscard]] const ReverseTerminalPcm* result() const noexcept;
private:
    struct State;
    explicit ReverseTerminalTask(std::shared_ptr<State>);
    const std::shared_ptr<State> state_;
    friend class WarpRenderCache;
};

// Owning worker queue associated with one decode cache. The cache outlives
// the queue and all result leases returned by it.
class WarpRenderCache {
public:
    explicit WarpRenderCache(DecodeCache&);
    WarpRenderCache(DecodeCache&, media::AnalysisCache&);
    ~WarpRenderCache();

    [[nodiscard]] std::shared_ptr<const WarpTask> request(WarpRenderPlan,
        std::optional<WarpInputChannel> = {});
    // Uses the analysis cache supplied to this queue, when available.
    [[nodiscard]] std::shared_ptr<const WarpTask> request(WarpRenderPlan, WarpTimingSettings);
    // An optional value-only draft on its own process-owned worker. The full
    // Warp queue remains available while this native render is occupied.
    [[nodiscard]] static std::shared_ptr<const ReverseTerminalTask> requestReverseTerminal(
        std::uint64_t owner, const ReverseTerminalRequest&) noexcept;

private:
    struct Worker;
    struct ReverseTerminalWorker;
    std::unique_ptr<Worker> worker_;
};

} // namespace adi::audio
