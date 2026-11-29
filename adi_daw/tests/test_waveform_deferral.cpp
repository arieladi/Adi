// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/ui/waveform.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

namespace {
using namespace adi;
using namespace std::chrono_literals;
int failed = 0;

void check(bool value, const char* name) {
    if (!value) {
        ++failed;
        std::printf("FAIL: %s\n", name);
    }
}

void idle(ui::WaveformCache& cache) {
    for (int attempt = 0; attempt != 2000 && !cache.idle(); ++attempt)
        std::this_thread::sleep_for(1ms);
    check(cache.idle(), "waveform worker reaches idle");
}

media::PeakResult knownPeaks(std::string hash) {
    return {media::PeakProblem::none, {}, media::MediaPeaks{
        std::move(hash), 44100, 1, 1, 1, {{-0.25f, 0.25f}}}};
}

void deferredReadsAreNotCached() {
    std::atomic_bool available{false};
    std::atomic_bool sawHash{false};
    std::atomic_int transientCalls{0};
    engine::AudioClipSource audio;
    audio.mediaId = 4;
    audio.mediaInfo.emplace();
    audio.mediaInfo->contentHash = "captured-source-hash";
    const auto peaks = [&](std::optional<std::int64_t> id, const std::string& expected, std::stop_token)
        -> std::optional<media::PeakResult> {
        sawHash = id == audio.mediaId && expected == audio.mediaInfo->contentHash;
        if (!available) return std::nullopt;
        return knownPeaks(audio.mediaInfo->contentHash);
    };
    const auto transients = [&](std::int64_t, const std::string&, std::stop_token)
        -> std::optional<std::vector<std::uint64_t>> {
        ++transientCalls;
        if (!available) return std::nullopt;
        return std::vector<std::uint64_t>{};
    };
#if defined(ADI_TEST_LEGACY_WAVEFORM)
    ui::WaveformCache cache(
        [&](auto id, const auto& hash, auto stop) {
            return peaks(id, hash, stop).value_or(media::PeakResult{media::PeakProblem::database, "admission busy", {}});
        },
        [&](auto id, const auto& hash, auto stop) {
            return transients(id, hash, stop).value_or(std::vector<std::uint64_t>{});
        });
#else
    ui::WaveformCache cache(ui::WaveformCache::RetryableBuilders{peaks, transients});
#endif
    (void)cache.peaks(audio);
    (void)cache.transients(audio);
    idle(cache);
    check(sawHash, "the file builder receives the expected content hash with its row ID");
    check(!cache.holds(audio.mediaInfo->contentHash) && cache.problem().empty(),
          "temporary admission failure retains no peak data and no lasting error");
    available = true;
    check(!cache.transients(audio), "a transient attempt denied by admission has no cached empty success");
    (void)cache.peaks(audio);
    idle(cache);
    const auto empty = cache.transients(audio);
    check(empty && empty->empty() && transientCalls == 2,
          "the retry runs and caches a genuinely empty transient result once");
    check(cache.peaks(audio) && cache.builds() == 2,
          "a later request can build and cache peaks after admission becomes available");
}
} // namespace

int main() {
    deferredReadsAreNotCached();
    std::printf("waveform cache deferral: %d failures\n", failed);
    return failed == 0 ? 0 : 1;
}
