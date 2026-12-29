// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "media_ops.hpp"

namespace adi::media {
// Only after resolution and hash verification. A file at the project root
// can still be a user's original. Only freeze outputs have an owned name there.
inline bool ownedSampleLocation(const std::filesystem::path& folder, const std::filesystem::path& file,
                                const std::string& hash) {
    namespace fs = std::filesystem;
    const auto relative = file.lexically_relative(folder);
    if (relative.empty() || relative.is_absolute() || hasParentComponent(pathUtf8(relative))) return false;
    const auto first = *relative.begin();
    if (first != "audio" && first != "Samples" && relative != "freeze-" + hash + ".wav") return false;
    std::error_code error;
    const auto physical = fs::canonical(file, error);
    if (error) return false;
    const auto base = fs::canonical(folder, error);
    return !error && physical == base / relative;
}

inline std::filesystem::path ownedSample(const std::filesystem::path& folder, const Payload& row,
                                         std::stop_token stop = {}) {
    if (!row.at("rel_path").is_string()) return {};
    std::string error;
    const auto path = resolveMedia(folder, row, error, stop);
    if (path.empty() || !ownedSampleLocation(folder, path, row.at("hash_blake3").get<std::string>()))
        return {};
    return path;
}
} // namespace adi::media
