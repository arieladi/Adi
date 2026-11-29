// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <filesystem>
#include <stop_token>
#include <string_view>

namespace adi {
class Store;

namespace media {
// Inspect the caller's project read view for an existing song-owned file
// referenced by a captured media path. The returned path was verified by hash
// and must be checked again before committing a new reference.
[[nodiscard]] std::filesystem::path findOwnedMediaInHistory(Store&, std::string_view hash,
                                                            std::stop_token = {});
} // namespace media
} // namespace adi
