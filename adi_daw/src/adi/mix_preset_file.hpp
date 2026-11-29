// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/mix_presets.hpp"
#include <filesystem>
#include <optional>
#include <string_view>

namespace adi::mix {
// Readable v1 carrier shared by the library and standalone preset files.
enum class PresetScope { Function, MixSet };
struct PresetDocument {
    PresetScope scope = PresetScope::Function;
    MixSetPreset set;
    bool operator==(const PresetDocument &) const = default;
};
inline constexpr std::string_view functionPresetExtension = ".adifunction";
inline constexpr std::string_view mixSetPresetExtension = ".adimixset";
inline constexpr char mixSetCatalogueKey[] = "Channel Mix Sets";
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
// The location policy is shared by the card, the Browser and the save action.
// A missing library never falls back to the current working directory.
[[nodiscard]] std::filesystem::path presetDirectory(const std::filesystem::path &library,
                                                    std::optional<Function> = {});
[[nodiscard]] std::optional<PresetScope> presetScopeForFile(const std::filesystem::path &);
[[nodiscard]] std::optional<Function> presetKindForLibraryFile(const std::filesystem::path &library,
                                                              const std::filesystem::path &file);
[[nodiscard]] bool isLibraryPresetFile(const std::filesystem::path &library, std::optional<Function>,
                                       const std::filesystem::path &file);
// Resolve a user-entered name and provision its managed folder. Existing files
// still require explicit replacement at publication.
[[nodiscard]] std::filesystem::path namedPresetFile(const std::filesystem::path &library,
                                                    std::optional<Function>, std::string_view name);
} // namespace adi::mix
