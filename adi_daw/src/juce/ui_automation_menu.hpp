// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ui_shell.hpp"
#include "adi/ui/automation_mode.hpp"

namespace adi::ui {
// SC-555: after Show Automation, use the clicked control's target, even when a
// different envelope is selected in the Arrangement.
inline void addControlAutomationItems(juce::PopupMenu &menu, AdiRootComponent &root, std::int64_t track,
                                      const AutomationTarget &target, std::function<void()> reset) {
    const auto current = root.current();
    const auto *lane = current ? envelopeOf(*current, target).lane : nullptr;
    if (lane || target.ownerKind == "routing" || (target.ownerKind == "track" && target.paramRef == "pan"))
        menu.addItem("Show Automation In New Lane", !root.editStore().readOnly(), false,
                     [safe = juce::Component::SafePointer<AdiRootComponent>(&root), track, target] {
                         if (safe)
                             safe->addAutomationLane(track, target);
                     });
    if (lane) {
        root.addReenableAutomation(menu, lane);
        juce::PopupMenu::Item item("Return to Default");
        item.shortcutKeyDescription = "Del";
        item.action = std::move(reset);
        menu.addItem(std::move(item));
    }
    root.addAutomationDeleteItem(menu, target);
    if (lane) {
        menu.addSeparator();
        menu.addItem("Edit MIDI Map", !root.editStore().readOnly(), false,
                     [safe = juce::Component::SafePointer<AdiRootComponent>(&root), target] {
                         if (safe)
                             safe->armMidiMap(target);
                     });
        menu.addItem("Edit Key Map", false, false, [] {});
        menu.addItem("Copy Parameter Name", [name = target.paramName] {
            juce::SystemClipboard::copyTextToClipboard(juce::String(name));
        });
    }
}
} // namespace adi::ui
