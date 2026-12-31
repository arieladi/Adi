// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/controller_maps.hpp"
#include <algorithm>
#include <cmath>
#include <optional>

namespace adi::ui {
// SC-59. One physical control and target per binding. All values here are
// normalized, including the endpoints of an inverted mapping. Only the
// resolved target value reaches the ordinary parameter gesture.
struct ControllerMove {
    std::optional<double> physical;
    double lastRead = 0.;
    bool caught = false, offset = false;

    std::optional<double> update(int raw, ControllerMode mode, ControllerTakeover takeover,
                                 double low, double high, double current, int steps, bool onOff, bool fine) {
        if (raw < 0 || raw > 127 || !std::isfinite(current) || !std::isfinite(low) || !std::isfinite(high))
            return {};
        low = std::clamp(low, 0., 1.);
        high = std::clamp(high, 0., 1.);
        current = std::clamp(current, 0., 1.);
        const auto [bottom, top] = std::minmax(low, high);
        const auto knob = static_cast<double>(raw) / 127.;
        if (mode == ControllerMode::Toggle)
            return current < (low + high) * .5 ? top : bottom;
        if (mode == ControllerMode::Relative) {
            // Recognize both single-step and accelerated pulses in Two's Complement
            // (1..15 / 113..127) and Binary Offset (49..63 / 65..79); never let a
            // neutral 0 or 64 pulse slam the parameter.
            if ((raw >= 1 && raw <= 15) || (raw >= 113 && raw <= 127))
                offset = false;
            else if ((raw >= 49 && raw <= 63) || (raw >= 65 && raw <= 79))
                offset = true;
            else if (raw == 0 || raw == 64)
                return {};
            const int ticks = offset ? raw - 64 : raw < 64 ? raw : raw - 128;
            if (ticks == 0) return {};
            const double step = steps > 1 ? 1. / (steps - 1) : (top - bottom) / (fine ? 1270. : 127.);
            return std::clamp(current + (low > high ? -step : step) * ticks, bottom, top);
        }
        // Live manual 33.2.3: switches use a controller interval.
        if (onOff)
            return static_cast<double>((knob >= bottom && knob <= top) != (low > high));

        const auto previous = physical;
        physical = knob;
        // The next pulse may still see the value from before pickup. Only a
        // changed reading away from our own mapped value means an external edit.
        if (caught && previous && low != high && takeover != ControllerTakeover::Jump) {
            const double tolerance = steps > 1 ? .5 / (steps - 1) + 1e-4 : 1e-3;
            if (std::abs(current - lastRead) > tolerance &&
                std::abs(current - std::lerp(low, high, *previous)) > tolerance)
                caught = false;
        }
        lastRead = current;
        if (low == high || caught || takeover == ControllerTakeover::Jump)
            return std::lerp(low, high, knob);
        const double wanted = std::clamp((current - low) / (high - low), 0., 1.);
        if (std::abs(knob - wanted) <= .5 / 127. ||
            (previous && (*previous - wanted) * (knob - wanted) <= 0.)) {
            caught = true;
            return std::lerp(low, high, knob);
        }
        if (takeover == ControllerTakeover::Pickup || !previous || *previous == knob)
            return {};
        // Scaling: consume the same fraction of the remaining travel on
        // both sides. Either physical endpoint reaches its mapped endpoint.
        const double edge = knob > *previous ? 1. : 0.;
        return std::lerp(current, edge == 1. ? high : low, (knob - *previous) / (edge - *previous));
    }
};
} // namespace adi::ui
