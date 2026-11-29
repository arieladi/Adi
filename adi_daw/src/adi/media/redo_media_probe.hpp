// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace adi {
class Store;

namespace media {

enum class RedoMediaStatus { matches, unavailable, pending };

struct RedoMediaFinding {
    std::int64_t mediaId = 0;
    std::string expectedBlake3;
    std::filesystem::path resolvedPath;
    RedoMediaStatus status = RedoMediaStatus::unavailable;
    std::string detail;
};

struct RedoMediaProbe {
    std::optional<std::int64_t> ownerHead;
    std::optional<std::int64_t> redoTransaction;
    std::vector<RedoMediaFinding> sources;
    std::string error;
};

// Owner-thread diagnostic. Replay the next transaction on an in-memory copy
// and check external pool, audio-clip and freeze references restored by that
// step. Device sample blobs are outside this probe. A finding describes the
// observed bytes without choosing what the actual Redo should do.
[[nodiscard]] RedoMediaProbe probeNextRedoMedia(Store&, std::stop_token = {});

} // namespace media
} // namespace adi
