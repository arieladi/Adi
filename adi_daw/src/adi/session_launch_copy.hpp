// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/row_capture.hpp"
#include <stdexcept>
#include <utility>

namespace adi::session_copy {
inline bool storedFlag(const Payload& row, const char* field) {
    const auto value = adi::detail::signedInteger(row.at(field));
    if (value != 0 && value != 1)
        throw std::runtime_error("invalid captured Session flag " + std::string(field));
    return value == 1;
}

template<class Append>
void appendLaunchSettings(const Payload& settings, std::int64_t clip, Append&& append) {
    if (settings.size() != 16)
        throw std::runtime_error("captured slot uses unrecognized launch settings");
    append("session.setLaunchMode", {{"clip", clip}, {"mode", settings.at("launch_mode")}});
    append("session.setLaunchQuant", {{"clip", clip}, {"quant", settings.at("launch_quant")}});
    append("session.setLaunchSettings", {{"clip", clip}, {"legato", storedFlag(settings, "legato")},
        {"velocity", settings.at("velocity_amount")}, {"fade", storedFlag(settings, "clip_fade")},
        {"ram", storedFlag(settings, "ram_mode")}});
    Payload follow{{"clip", clip}, {"enabled", storedFlag(settings, "follow_enabled")},
        {"linked", storedFlag(settings, "follow_linked")}, {"loops", settings.at("follow_loop_count")},
        {"duration", settings.at("follow_duration_ticks")}, {"actionA", settings.at("follow_a")},
        {"actionB", settings.at("follow_b")}, {"chanceB", settings.at("follow_b_chance")}};
    if (!settings.at("follow_a_scene_id").is_null())
        follow["jumpA"] = settings.at("follow_a_scene_id");
    if (!settings.at("follow_b_scene_id").is_null())
        follow["jumpB"] = settings.at("follow_b_scene_id");
    append("session.setFollowAction", std::move(follow));
}

} // namespace adi::session_copy
