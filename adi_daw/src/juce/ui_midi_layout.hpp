// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/controller_layout.hpp"
#include "adi/ui/note_geometry.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <array>
#include <functional>

namespace adi::ui {

// Edit a private copy. Only Save hands a layout back to the track.
class MidiLayoutEditor final : public juce::Component {
    class Count final : public juce::TextEditor {
      public:
        explicit Count(int limit) : maximum(limit) {
            setInputRestrictions(0, "0123456789");
            onReturnKey = onFocusLost = [this] { accept(); };
        }
        void show(int n) {
            current = n;
            setText(juce::String(n), false);
        }
        int accept() {
            const auto typed = getText();
            const auto digits = typed.trimCharactersAtStart("0");
            const int n = digits.length() <= 2 && digits.containsOnly("0123456789") ? digits.getIntValue() : 0;
            show(n >= 1 && n <= maximum ? n : current);
            return current;
        }
        bool keyPressed(const juce::KeyPress &k) override {
            const auto code = k.getKeyCode();
            if (code != juce::KeyPress::upKey && code != juce::KeyPress::downKey)
                return juce::TextEditor::keyPressed(k);
            show(std::clamp(accept() + (code == juce::KeyPress::upKey ? 1 : -1), 1, maximum));
            selectAll();
            return true;
        }
      private:
        int current = 1;
        const int maximum;
    };

  public:
    juce::ComboBox key, octave, pitch, subset, unfilled;
    Count skip{18}, interval{19};
    juce::TextButton reset{"Reset"}, cancel{"Cancel"}, save{"Save"};
    std::function<bool(const CustomControllerLayout &)> onSave;

    explicit MidiLayoutEditor(const CustomControllerLayout &initial) {
        setTitle("Configure MIDI Layout");
        for (int i = 0; i < 128; ++i)
            key.addItem(juce::String(noteName(i)) + " (" + juce::String(i) + ")", i + 1);
        for (int i = 0; i <= 6; ++i)
            octave.addItem(juce::String(i), i + 1);
        for (const auto *name : {"C", "C#", "D♭", "D", "D#", "E♭", "E", "E#|F♭", "F", "F#",
                                 "G♭", "G", "G#", "A♭", "A", "A#", "B♭", "B", "B#|C♭"})
            pitch.addItem(juce::String::fromUTF8(name), pitch.getNumItems() + 1);
        subset.addItemList({"All Keys", "Black Keys", "White Keys"}, 1);
        unfilled.addItemList({"Silence", "Following Notes"}, 1);
        const std::array names{"Key", "Play: Octave", "Play: Pitch Class", "Map To", "Skip Every (Notes)",
                               "Octave Every (Keys)", "Unfilled Notes Play"};
        for (std::size_t i = 0; i < fields.size(); ++i) {
            labels[i].setText(names[i], juce::dontSendNotification);
            fields[i]->setTitle(names[i]);
            addAndMakeVisible(labels[i]);
            addAndMakeVisible(*fields[i]);
        }
        pinned.setText("Pinned Note", juce::dontSendNotification);
        options.setText("Layout Options", juce::dontSendNotification);
        addAndMakeVisible(pinned);
        addAndMakeVisible(options);
        for (auto *button : {&reset, &cancel, &save}) addAndMakeVisible(button);
        reset.onClick = [this] { show({}); };
        cancel.onClick = [this] { close(); };
        save.onClick = [this] {
            const CustomControllerLayout value{key.getSelectedItemIndex(), octave.getSelectedItemIndex(),
                pitch.getSelectedItemIndex(), static_cast<ControllerLayout>(subset.getSelectedItemIndex()),
                skip.accept(), interval.accept(), unfilled.getSelectedItemIndex() == 1};
            if (value.fits19Edo() && onSave && onSave(value)) close();
        };
        show(initial);
        setSize(380, 334);
    }

    void resized() override {
        auto area = getLocalBounds().reduced(12);
        for (std::size_t i = 0; i < fields.size(); ++i) {
            if (i == 0 || i == 3)
                (i == 0 ? pinned : options).setBounds(area.removeFromTop(28));
            auto row = area.removeFromTop(30).reduced(4, 3);
            labels[i].setBounds(row.removeFromLeft(160));
            fields[i]->setBounds(row);
        }
        auto buttons = area.removeFromBottom(26);
        reset.setBounds(buttons.removeFromLeft(80));
        save.setBounds(buttons.removeFromRight(80));
        buttons.removeFromRight(6);
        cancel.setBounds(buttons.removeFromRight(80));
    }

  private:
    juce::Label pinned, options;
    std::array<juce::Label, 7> labels;
    std::array<juce::Component *, 7> fields{&key, &octave, &pitch, &subset, &skip, &interval, &unfilled};

    void show(const CustomControllerLayout &layout) {
        constexpr auto quiet = juce::dontSendNotification;
        key.setSelectedItemIndex(static_cast<int>(layout.key), quiet);
        octave.setSelectedItemIndex(static_cast<int>(layout.octave), quiet);
        pitch.setSelectedItemIndex(static_cast<int>(layout.pitchClass), quiet);
        subset.setSelectedItemIndex(static_cast<int>(layout.mapTo), quiet);
        unfilled.setSelectedItemIndex(layout.following ? 1 : 0, quiet);
        skip.show(static_cast<int>(layout.skipEvery));
        interval.show(static_cast<int>(layout.octaveEvery));
    }
    void close() {
        if (auto *window = findParentComponentOfClass<juce::DialogWindow>())
            window->exitModalState(0);
    }
};
} // namespace adi::ui
