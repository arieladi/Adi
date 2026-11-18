// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/mix_presets.hpp"
#include <filesystem>
#include <optional>
#include <string_view>

namespace adi::mix {
// Proposed native-only v1 carrier; extensions/storage await win's preset ADR.
enum class PresetScope { Function, MixSet };
struct PresetDocument {
    PresetScope scope = PresetScope::Function;
    MixSetPreset set;
    bool operator==(const PresetDocument &) const = default;
};
inline constexpr std::string_view functionPresetExtension = ".adifunction";
inline constexpr std::string_view mixSetPresetExtension = ".adimixset";
struct PresetFileResult {
    bool ok = false;
    std::string error, warning;
};
[[nodiscard]] std::optional<std::string> encodePreset(const PresetDocument &, std::string &error);
// No partial output on failure. Duplicate keys, excessive depth/count/bytes,
// unknown format/version/fields/kinds and invalid controls are rejected.
[[nodiscard]] std::optional<PresetDocument> decodePreset(std::string_view, std::string &error);
[[nodiscard]] std::optional<PresetDocument> readPreset(const std::filesystem::path &,
                                                       std::string &error);
// Saves are not project ops. Closed private staging + authoritative atomic
// publication; an existing target is replaced only when explicitly requested.
[[nodiscard]] PresetFileResult writePreset(const std::filesystem::path &, const PresetDocument &,
                                           bool replace = false);
// No directory creation or scan, and no fallback into the current directory.
[[nodiscard]] std::filesystem::path presetDirectory(std::optional<Function> = {});
} // namespace adi::mix
