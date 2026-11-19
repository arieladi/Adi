// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/mix/eq_processing.hpp"
#include <memory>

namespace adi::mix::eq {
// The serial adapter runs EQ and an optional routed Carve stage. An absent external EQ bus is silent.
// Stopped release/reprepare retains the same authored EQ learning object.
[[nodiscard]] std::unique_ptr<EqProcessingBackend> makeBackend(bool offline = false);
} // namespace adi::mix::eq
