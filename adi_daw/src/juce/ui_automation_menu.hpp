// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ui_shell.hpp"
#include "adi/ui/automation_mode.hpp"

namespace adi::ui {
// Popup items have no tooltip property. Keep the ordinary menu drawing
// and give disabled commands a component that can explain the missing action.
class UnavailableMenuCommand final : public juce::PopupMenu::CustomComponent, public juce::SettableTooltipClient {
  public:
    explicit UnavailableMenuCommand(const juce::String &reason) { setTooltip(reason); }
    void getIdealSize(int &width, int &height) override {
        if (const auto *entry = getItem())
            getLookAndFeel().getIdealPopupMenuItemSize(entry->text + "  " + entry->shortcutKeyDescription,
                                                       false, 0, width, height);
    }
    void paint(juce::Graphics &g) override {
        if (const auto *entry = getItem())
            getLookAndFeel().drawPopupMenuItem(g, getLocalBounds(), false, false, false, false, false, entry->text,
                                                entry->shortcutKeyDescription, nullptr, nullptr);
    }
};

inline void addUnavailableMenuItem(juce::PopupMenu &menu, const char *text, const char *reason,
                                   const char *shortcut = "") {
    juce::PopupMenu::Item entry(text);
    entry.isEnabled = false;
    entry.shortcutKeyDescription = shortcut;
    entry.customComponent = new UnavailableMenuCommand(reason);
    menu.addItem(std::move(entry));
}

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
    menu.addSeparator();
    {
        juce::PopupMenu::Item midiEntry("Edit MIDI Map");
        midiEntry.shortcutKeyDescription = "Ctrl+M";
        midiEntry.isEnabled = !root.editStore().readOnly();
        midiEntry.action = [safe = juce::Component::SafePointer<AdiRootComponent>(&root), target] {
            if (safe)
                safe->armMidiMap(target);
        };
        menu.addItem(std::move(midiEntry));
    }
    addUnavailableMenuItem(menu, "Edit Key Map", "Computer keys cannot be mapped to controls yet.", "Ctrl+K");
    menu.addItem("Copy Parameter Name", [name = target.paramName] {
        juce::SystemClipboard::copyTextToClipboard(juce::String(name));
    });
}
} // namespace adi::ui
