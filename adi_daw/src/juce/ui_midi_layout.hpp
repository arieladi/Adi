// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/controller_layout.hpp"
#include "adi/ui/note_geometry.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <array>
#include <functional>

namespace adi::ui {

// Accepted typed counts enter history independently. Reset previews a new
// layout until Save. Cancel leaves already accepted counts on the track.
class MidiLayoutEditor final : public juce::Component {
    class Count final : public juce::TextEditor {
      public:
        explicit Count(int limit) : maximum(limit) {
            // Validate the whole entry in accept(). Filtering characters would turn a pasted -3 into 3.
            onReturnKey = onFocusLost = [this] {
                const int previous = current;
                if (accept() != previous && onTyped && !onTyped(current))
                    show(previous);
            };
        }
        std::function<bool(int)> onTyped;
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
    Count skip, interval;
    juce::TextButton reset{"Reset"}, cancel{"Cancel"}, save{"Save"};
    std::function<bool(const CustomControllerLayout &, const CustomControllerLayout &)> onSave;

    MidiLayoutEditor(const CustomControllerLayout &initial, int divisions)
        : skip(divisions - 1), interval(CustomControllerLayout::maxInterval(divisions)),
          edo(divisions), committed(initial) {
        skip.onTyped = [this](int n) { return commitCount(n, &CustomControllerLayout::skipEvery); };
        interval.onTyped = [this](int n) { return commitCount(n, &CustomControllerLayout::octaveEvery); };
        setTitle("Configure MIDI Layout");
        for (int i = 0; i < 128; ++i)
            key.addItem(juce::String(noteName(i)) + " (" + juce::String(i) + ")", i + 1);
        for (int i = CustomControllerLayout::firstOctave(edo); i <= CustomControllerLayout::lastOctave(edo); ++i)
            octave.addItem(juce::String(i), octave.getNumItems() + 1);
        if (edo == 7) {
            for (int i = 0; i < edo; ++i)
                pitch.addItem(juce::String(i) + "\\7", i + 1);
        } else {
            for (const auto *name : {"C", "C#", "D♭", "D", "D#", "E♭", "E", "E#|F♭", "F", "F#",
                                     "G♭", "G", "G#", "A♭", "A", "A#", "B♭", "B", "B#|C♭"})
                pitch.addItem(juce::String::fromUTF8(name), pitch.getNumItems() + 1);
        }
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
        reset.onClick = [this] {
            CustomControllerLayout defaults;
            defaults.octaveEvery = edo;
            show(defaults);
        };
        cancel.onClick = [this] { close(); };
        save.onClick = [this] {
            const CustomControllerLayout value{key.getSelectedItemIndex(),
                octave.getSelectedItemIndex() + CustomControllerLayout::firstOctave(edo),
                pitch.getSelectedItemIndex(), static_cast<ControllerLayout>(subset.getSelectedItemIndex()),
                skip.accept(), interval.accept(), unfilled.getSelectedItemIndex() == 1};
            if (value.fits(edo) && onSave && onSave(value, committed)) close();
        };
        show(forTuning(initial));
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
    const int edo;
    CustomControllerLayout committed;
    // Keep the stored values for Cancel, Undo and the stale-editor check.
    CustomControllerLayout forTuning(CustomControllerLayout value) const {
        using Layout = CustomControllerLayout;
        value.octave = std::clamp<std::int64_t>(value.octave, Layout::firstOctave(edo), Layout::lastOctave(edo));
        value.pitchClass = std::clamp<std::int64_t>(value.pitchClass, 0, edo - 1);
        value.skipEvery = std::clamp<std::int64_t>(value.skipEvery, 1, edo - 1);
        value.octaveEvery = std::clamp<std::int64_t>(value.octaveEvery, 1, Layout::maxInterval(edo));
        return value;
    }
    bool commitCount(int count, std::int64_t CustomControllerLayout::*field) {
        auto next = forTuning(committed);
        next.*field = count;
        if (!onSave || !onSave(next, committed)) return false;
        committed = next;
        return true;
    }
    juce::Label pinned, options;
    std::array<juce::Label, 7> labels;
    std::array<juce::Component *, 7> fields{&key, &octave, &pitch, &subset, &skip, &interval, &unfilled};

    void show(const CustomControllerLayout &layout) {
        constexpr auto quiet = juce::dontSendNotification;
        key.setSelectedItemIndex(static_cast<int>(layout.key), quiet);
        octave.setSelectedItemIndex(static_cast<int>(layout.octave) - CustomControllerLayout::firstOctave(edo), quiet);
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
