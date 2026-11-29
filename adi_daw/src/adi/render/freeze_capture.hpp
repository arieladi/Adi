// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/media/publish_file.hpp"
#include "adi/render/queue.hpp"
#include <array>
#include <compare>
#include <map>
#include <mutex>
namespace adi::render {
struct FreezeCaptureSpec {
    std::vector<std::int64_t> tracks;
    std::int64_t endSample = 0; // exclusive, from sample zero, includes explicit tail
    engine::SessionSpec session;
    audio::WavFormat format = audio::WavFormat::Float32;
    std::uint64_t documentGeneration = 0; // owner identity captured when the job starts
    bool wholeGroups = false;
    bool acknowledgeChildAudioRoutes = false;
    // Bypass only the lookup. A successful commit can still remember this result.
    bool bypassRecipeLookup = false;
};
struct FrozenStreamCapture {
    std::int64_t track = 0;
    std::filesystem::path preFx, postFx;
    std::int64_t preFxLatency = 0, postFxLatency = 0;
    engine::OfflineSourceInfo source;
    std::string fingerprint; // from the immutable backup, before any progress callback
    bool wholeGroup = false;
    std::vector<engine::OfflineSourceInfo> contributors{};
};
struct FreezeRecipeKey {
    std::string hex;
    friend bool operator==(const FreezeRecipeKey&, const FreezeRecipeKey&) = default;
};
// Deterministic, typed key from already captured source facts. Runtime identities
// describe what actually loaded. Call after checking the capture format/range.
[[nodiscard]] FreezeRecipeKey freezeRecipeKey(const FreezeCaptureSpec&,
                                             std::span<const FrozenStreamCapture>);
class FreezeRecipeMemo;
class FreezeAudioCapture {
  public:
    [[nodiscard]] bool ready() const noexcept;
    [[nodiscard]] const std::string &error() const noexcept {
        return error_;
    }
    [[nodiscard]] bool cancelled() const noexcept;
    [[nodiscard]] std::uint64_t sourceGeneration() const noexcept;
    [[nodiscard]] std::stop_token stopToken() const noexcept;
    [[nodiscard]] const std::vector<FrozenStreamCapture> &streams() const noexcept;
    [[nodiscard]] const std::filesystem::path &directory() const noexcept;
    [[nodiscard]] const std::string &sourceFile() const noexcept;
    [[nodiscard]] std::optional<std::int64_t> sourceHead() const noexcept;
    [[nodiscard]] bool reusedKeptWavs() const noexcept;
    // Freeze commit calls this only after the journal transaction succeeds.
    // A missing advisory record never impairs a committed freeze.
    void rememberCommittedRecipe(Store&) const noexcept;

  private:
    struct Data;
    std::shared_ptr<Data> data_;
    std::string error_;
    bool cancelled_ = false;
    friend FreezeAudioCapture captureFreezeAudio(Store &, FreezeCaptureSpec, engine::DeviceLoader, Control,
                                                 std::shared_ptr<FreezeRecipeMemo>);
};
// Document owner/worker only, not the audio driver. One immutable SQLite backup
// (including WAL), one loaded Session, one processing pass for all tap streams.
// Private sources remain owned by this value for publication/recovery; no
// project operation is committed and no public destination is replaced.
[[nodiscard]] FreezeAudioCapture captureFreezeAudio(Store &, FreezeCaptureSpec, engine::DeviceLoader = {},
                                                    Control = {});
// Advisory reuse of the caller's committed Freeze recipes. Each
// prospective hit is reverified and copied into normal private capture files.
[[nodiscard]] FreezeAudioCapture captureFreezeAudio(Store &, FreezeCaptureSpec, engine::DeviceLoader, Control,
                                                    std::shared_ptr<FreezeRecipeMemo>);

class FreezeRecipeMemo {
  private:
    struct KeptMedia {
        std::int64_t id = 0;
        std::string hash;
    };
    struct Key {
        std::string sourceFile, projectUuid;
        // A preserved copy can share the UUID, and later occupy the same path.
        media::FileIdentity nativeFile;
        std::string digest;
        auto operator<=>(const Key&) const = default;
    };
    using KeptTaps = std::vector<std::array<KeptMedia, 2>>;
    std::mutex mutex_;
    std::map<Key, KeptTaps> records_;
    friend class FreezeAudioCapture;
    friend FreezeAudioCapture captureFreezeAudio(Store &, FreezeCaptureSpec, engine::DeviceLoader, Control,
                                                 std::shared_ptr<FreezeRecipeMemo>);
};
} // namespace adi::render
