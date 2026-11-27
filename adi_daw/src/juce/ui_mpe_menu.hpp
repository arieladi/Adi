// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/engine/mpe_output.hpp"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <optional>

namespace adi::ui {

inline juce::PopupMenu mpeOutputZoneMenu(std::optional<engine::MpeOutputZone> current,
                                         const std::function<void(engine::MpeOutputZone)> &choose) {
    juce::PopupMenu menu;
    for (const bool upper : {false, true}) {
        juce::PopupMenu range;
        for (std::uint8_t members = 1; members <= 15; ++members) {
            const engine::MpeOutputZone zone{upper, members};
            const int first = upper ? 16 - members : 2;
            const int last = upper ? 15 : 1 + members;
            const auto label = first == last ? "Channel " + juce::String(first)
                                            : "Channels " + juce::String(first) + "-" + juce::String(last);
            range.addItem(label, true, current == zone, [choose, zone] { choose(zone); });
        }
        menu.addSubMenu(upper ? "Upper Zone" : "Lower Zone", range);
    }
    return menu;
}

} // namespace adi::ui
