// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/engine/session.hpp"
#include "adi/mix_presets.hpp"
namespace adi::mix {
// Explicit owner commands only. No processing or polling is added to callbacks.
[[nodiscard]] std::optional<FunctionPreset> captureFunctionPreset(device::DeviceInstance &,
                                                                  Function, std::string &error,
                                                                  bool undoBaseline = false);
// Validate through the destination's actual native loader, without touching its
// running instance. Returns a complete, owned canonical authored image.
[[nodiscard]] std::optional<FunctionPreset> preflightFunctionPreset(const FunctionPreset &,
                                                                    const engine::DeviceLoader &,
                                                                    const engine::SessionSpec &,
                                                                    std::string &error);
} // namespace adi::mix
