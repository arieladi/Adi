// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/engine/session.hpp"

namespace adi::device {
std::unique_ptr<DeviceInstance> makeMixGateFunction(const engine::DeviceRequest &, std::string &error);
}
