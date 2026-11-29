// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/mix_functions.hpp"
#include "adi/ops.hpp"
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace adi::mix {
// An owned authored-state image, not a device copy: no device/route IDs,
// automation, live DSP state, plug-in references or source-project dependency.
// File location/encoding is a separate policy from these in-memory operations.
struct FunctionPreset {
    Function kind = Function::Eq;
    std::map<std::string, double> parameters;
    std::map<std::string, std::vector<std::uint8_t>> states;
    // Early v1 files omitted the outer switch. Retain it on existing functions.
    std::optional<bool> enabled = true;
    bool operator==(const FunctionPreset &) const = default;
};
struct MixSetPreset {
    std::vector<FunctionPreset> functions;
    bool operator==(const MixSetPreset &) const = default;
};
// Owner-captured live authored state used only for first-touch Undo openers.
// Never serialized into the preset carrier as a destination identity.
struct PresetBaseline {
    std::int64_t device = 0;
    FunctionPreset image;
};
// All validation and preparation belongs to the store's owner, off audio.
// Duplicate functions, invalid normalized values and excessive resources refuse.
[[nodiscard]] bool validatePreset(const FunctionPreset &, std::string &error);
[[nodiscard]] bool validatePreset(const MixSetPreset &, std::string &error);
struct PreparedPresetLoad {
    bool ok = false;
    std::string error, sourceFile;
    std::vector<OpRequest> requests;
    CommitOptions options;
};
// A single-function preset edits that exact native identity; other functions and
// ordinary devices are not touched. Host/state capability preflight is the
// caller's responsibility before invoking these engine-owned edit preparers.
[[nodiscard]] PreparedPresetLoad prepareFunctionPreset(Store &, std::int64_t device,
                                                       const FunctionPreset &,
                                                       const FunctionPreset *baseline = nullptr,
                                                       std::optional<std::string> presetName = {});
// Replaces the whole native set in one batch. Matching kinds retain their
// identity/position, omitted functions are removed, missing functions use the
// root function tail. No ordinary device is deleted or has its state changed.
// This placement policy is an implementation proposal pending the storage ADR.
[[nodiscard]] PreparedPresetLoad prepareMixSetPreset(Store &, std::int64_t track,
                                                     const MixSetPreset &,
                                                     std::span<const PresetBaseline> = {},
                                                     std::int64_t retainedDeviceId = 0);
[[nodiscard]] CommitResult commitPresetLoad(Store &, const PreparedPresetLoad &,
                                            Actor = Actor::User);
} // namespace adi::mix
