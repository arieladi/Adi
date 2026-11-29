// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/control/agent_runtime.hpp"

#include <optional>
#include <string>

namespace adi::settings { class AppSettings; }

namespace adi::control {

/// Read the application's explicit AI setup. The caller owns settings access.
/// This checks configuration syntax. The agent Check owns process and provider availability.
[[nodiscard]] std::optional<AgentLaunch> resolveAgentLaunch(const settings::AppSettings&, std::string& reason);

}  // namespace adi::control
