// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "media_ops.hpp"
#include <optional>

namespace adi::media {
// Only after resolution and hash verification. A file at the project root
// can still be a user's original. Only freeze outputs have an owned name there.
inline std::optional<std::filesystem::path> ownedSampleRelative(const std::filesystem::path& folder,
                                                                const std::filesystem::path& file,
                                                                const std::string& hash) {
    namespace fs = std::filesystem;
    std::error_code error;
    const auto base = fs::canonical(folder, error);
    if (error) return std::nullopt;
    const auto physical = fs::canonical(file, error);
    if (error) return std::nullopt;
    const auto relative = physical.lexically_relative(base);
    if (relative.empty() || relative.is_absolute() || hasParentComponent(pathUtf8(relative))) return std::nullopt;
    const auto first = *relative.begin();
    if (first != "audio" && first != "Samples" && relative != "freeze-" + hash + ".wav") return std::nullopt;
    auto current = fs::absolute(file, error);
    if (error) return std::nullopt;
    bool leaf = true;
    while (!current.empty()) {
        if (current.filename() == "..") return std::nullopt;
        if (fs::equivalent(current, base, error) && !error) break;
        error.clear();
        const auto status = fs::symlink_status(current, error);
        if (error) return std::nullopt;
        if (leaf ? status.type() != fs::file_type::regular : status.type() != fs::file_type::directory)
            return std::nullopt;
        leaf = false;
        const auto parent = current.parent_path();
        if (parent == current) return std::nullopt;
        current = parent;
    }
    if (current.empty()) return std::nullopt;
    return relative;
}

inline bool ownedSampleLocation(const std::filesystem::path& folder, const std::filesystem::path& file,
                                const std::string& hash) {
    return ownedSampleRelative(folder, file, hash).has_value();
}

inline std::filesystem::path ownedSample(const std::filesystem::path& folder, const Payload& row,
                                         std::stop_token stop = {}) {
    if (!row.at("rel_path").is_string()) return {};
    std::string error;
    const auto path = resolveMedia(folder, row, error, stop);
    if (path.empty()) return {};
    const auto relative = ownedSampleRelative(folder, path, row.at("hash_blake3").get<std::string>());
    if (!relative) return {};
    return folder / *relative;
}
} // namespace adi::media
