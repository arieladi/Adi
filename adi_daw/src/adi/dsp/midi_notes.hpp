// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "juce/device_model.hpp"

namespace adi::engine { struct DeviceRequest; }
namespace adi::device {
std::unique_ptr<DeviceInstance> makeMidiEffect(const engine::DeviceRequest&);
}
