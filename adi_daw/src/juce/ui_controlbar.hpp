// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/engine/transport.hpp"
#include "adi/engine/late_blocks.hpp"
#include "adi/ui/meters.hpp"
#include "ui_controls.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <optional>
#include <string>
namespace adi::ui {
class AdiRootComponent;
std::int64_t adjustedPosition(std::int64_t tick, const std::vector<textproj::Meter> &meters, int part, int steps);
// One item of Live's control bar: a field with text, or a glyph, flat as Live's.
class BarItem : public juce::Button {
  public:
    enum class Glyph {
        None,
        Play,
        Stop,
        Record,
        Overdub,
        Follow,
        Undo,
        Redo,
        Metronome,
        NudgeDown,
        NudgeUp,
        AutomationArm,
        ReEnable,
        Capture,
        SessionRecord,
        PunchIn,
        Loop,
        PunchOut,
        Draw,
        Keyboard,
        Scale
    };
    BarItem(const juce::String &text, Glyph glyph = Glyph::None, bool boxed = true,
            bool dropdown = false);
    void paintButton(juce::Graphics &, bool over, bool down) override;
    void mouseDown(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    void enablementChanged() override;
    void visibilityChanged() override;
    void clicked(const juce::ModifierKeys &) override;
    std::function<void(const juce::ModifierKeys &)> onModifiedClick;
    std::function<void(bool)> onHold;
    void focusGained(FocusChangeType) override;
    void focusLost(FocusChangeType) override;
    void setText(const juce::String &t);
    // Live 12's focus ring: shown where the keyboard put the focus, never after a click.
    bool focusRing() const noexcept { return ring_; }
    std::function<void()> onFocus;
    std::function<void()> onDropdown;
    juce::String text;
    Glyph glyph;
    bool boxed, dropdown;
    bool workspaceSegment = false;
    bool pausedFollow = false;
    // Live's automation LED in a field's upper left corner (manual 6.5: the time signature fields
    // show one "when the Arrangement contains time signature changes").
    bool automationLed = false;
    bool overloadLed = false;
    void setCpuLevels(int average, int current);
    void setCountInPulse(bool counting, bool downbeat);

  private:
    int averageLevel_ = -1, currentLevel_ = -1;
    bool ring_ = false;
    bool countIn_ = false, pulse_ = false;
    bool dropdownPress_ = false;
    bool held_ = false;
};
// A numeric field keeps its typed entry and lets the digits be adjusted independently.
class BarValue final : public ValueSlider {
  public:
    BarValue(const juce::String &text, char separator, int parts, bool wholeBpmDrag = false);
    bool keyPressed(const juce::KeyPress &) override;
    void mouseDown(const juce::MouseEvent &) override;
    void mouseWheelMove(const juce::MouseEvent &, const juce::MouseWheelDetails &) override;
    void paint(juce::Graphics &) override;
    void focusGained(FocusChangeType) override;
    void focusLost(FocusChangeType) override;
    void setText(const juce::String &);
    void setCountInPosition(engine::CountInPosition) noexcept;
    bool stepKey(const juce::KeyPress &);
    bool wheelAt(float x, const juce::MouseWheelDetails &);
    std::function<juce::String(int part, double steps, bool commit)> adjust;
    std::function<void()> onClick;
    juce::String text;
    bool automationLed = false;

  private:
    const juce::String &displayText() const noexcept { return preview_.isEmpty() ? text : preview_; }
    float partBoundary(int part) const;
    int partAt(float x) const;
    juce::String preview_;
    char separator_;
    int parts_, part_ = 0;
    double fineRemainder_ = 0.;
    double smoothWheel_ = 0.;
    int smoothWheelPart_ = -1;
    bool focusRing_ = false;
    engine::CountInPosition countIn_;
};
// Live's control bar (manual 3.1): tempo and the metronome on the left, the
// transport and the loop in the middle, the global switches on the right.
class TransportBar final : public juce::Component {
  public:
    explicit TransportBar(AdiRootComponent &);
    ValueSlider grooveAmount;
    bool hasGroove = false;
    void paint(juce::Graphics &) override;
    void resized() override;
    // Refreshes the live fields: the tempo, the position, the transport's state.
    void refresh();
    void refreshScale();
    juce::PopupMenu scaleMenu(bool roots);
    bool changeScale(bool enabled, int rootKey, int scaleIndex);
    void refreshFollow();
    juce::PopupMenu metronomeMenu() const;
    struct CpuLoad {
        float current, average;
        bool missedDeadline = false, deviceReset = false;
        std::optional<engine::LateBlock> late{};
        bool diskUnderrun = false;
    };
    // The application supplies a sample at its message-thread timer rate.
    void setCpuLoad(std::optional<CpuLoad>, bool audioEngineOn = true);
    std::function<void(juce::PopupMenu)> onCpuMenu;
    // Navigate's Control Bar (§41.4.1.1): the focus returns to the control that last had it.
    void focus();
    void cancelDrags();
    // Live's Tempo and Time Signature fields (manual 9.1.1, 6.5): a click opens a field over one,
    // holding the value shown; Enter sets it at the play location (a value refused keeps the field
    // open, the Status Bar saying why), Esc or a click elsewhere closes it.
    void beginTempoEdit();
    void beginSignatureEdit();
    // Live's Arrangement Position fields (manual 6.1): typed, or up and down, a bar at a time.
    void beginPositionEdit();
    // Live's Loop Start and Loop Length fields (manual 6.6): typed, the start keeping the length, the
    // length keeping the start.
    void beginLoopStartEdit();
    void beginLoopLengthEdit();
    // The field being typed in: the tempo's or the signature's, or none.
    const BarValue *editing() const noexcept { return fieldEditor.isVisible() ? editing_ : nullptr; }
    class FieldEditor final : public juce::TextEditor {
      public:
        void bind(BarValue &, const juce::String &);
        bool keyPressed(const juce::KeyPress &) override;
        void mouseWheelMove(const juce::MouseEvent &, const juce::MouseWheelDetails &) override;

      private:
        void finishAdjustment();
        BarValue *field_ = nullptr;
        juce::String initial_;
    } fieldEditor;
    BarValue tempo{"120.00", '.', 2, true}, signature{"4 / 4", '/', 2}, position{"1.  1.  1", '.', 3},
        loopStart{"1.  1.  1", '.', 3}, loopLength{"4.  0.  0", '.', 3};
    class SampleRateField final : public juce::Label {
      public:
        std::function<void()> openSettings;
        void mouseDown(const juce::MouseEvent &event) override {
            pressed_ = event.mods.isLeftButtonDown() && !event.mods.isPopupMenu();
        }
        void mouseUp(const juce::MouseEvent &event) override {
            const bool clicked = pressed_ && event.mouseWasClicked() && getLocalBounds().contains(event.getPosition());
            pressed_ = false;
            if (clicked && openSettings)
                openSettings();
        }

      private:
        bool pressed_ = false;
    } sampleRate;
    BarItem link{"Link"}, tap{"Tap"},
        nudgeDown{{}, BarItem::Glyph::NudgeDown}, nudgeUp{{}, BarItem::Glyph::NudgeUp},
        metronome{{}, BarItem::Glyph::Metronome, true, true},
        quantize{juce::String::charToString(0x2014), BarItem::Glyph::None, true, true},
        scaleMode{{}, BarItem::Glyph::Scale}, scaleRoot{"C", BarItem::Glyph::None, true, true},
        scaleName{"Major", BarItem::Glyph::None, true, true}, follow{{}, BarItem::Glyph::Follow},
        undo{{}, BarItem::Glyph::Undo}, redo{{}, BarItem::Glyph::Redo},
        play{{}, BarItem::Glyph::Play, false}, stop{{}, BarItem::Glyph::Stop, false},
        record{{}, BarItem::Glyph::Record, false}, overdub{{}, BarItem::Glyph::Overdub},
        automationArm{{}, BarItem::Glyph::AutomationArm},
        reEnable{{}, BarItem::Glyph::ReEnable}, capture{{}, BarItem::Glyph::Capture},
        sessionRecord{{}, BarItem::Glyph::SessionRecord},
        punchIn{{}, BarItem::Glyph::PunchIn}, loop{{}, BarItem::Glyph::Loop},
        punchOut{{}, BarItem::Glyph::PunchOut},
        draw{{}, BarItem::Glyph::Draw}, keyboard{{}, BarItem::Glyph::Keyboard}, key{"Key"},
        midi{"MIDI"}, cpu{{}, BarItem::Glyph::None, true, true}, indicators{"In"}, midiOutIndicator{"Out"},
        arrangementPage{"Arrangement"}, mix{"Mix View"};
    // Room kept at the bar's left or right end for the hidden Browser's round button, which stands in
    // the Control Bar's row while the Overview is hidden, so it never covers the beat ruler's start
    // (the director's Mac test of 4 December). Zero otherwise.
    void setCornerRoom(int left, int right);
    int leftCornerRoom() const noexcept { return leftRoom_; }
    int rightCornerRoom() const noexcept { return rightRoom_; }

  private:
    bool scaleAvailable_ = false;
    int shownRoot_ = 0, shownScale_ = 0;
    int leftRoom_ = 0, rightRoom_ = 0;
    AdiRootComponent &root_;
    juce::Component *lastFocused_ = nullptr;
    void beginFieldEdit(BarValue &, const juce::String &text, std::function<bool(const std::string &)> commit);
    enum class TimeField { Position, LoopStart, LoopLength };
    juce::String adjustTime(TimeField, int part, double steps, bool commit);
    BarValue *editing_ = nullptr;
    std::function<bool(const std::string &)> commit_;
    bool showAverage_ = true, showCurrent_ = false, textCurrent_ = false;
    std::optional<CpuLoad> cpuLoad_;
    std::int64_t diskUntil_ = 0;
    int shownCpuPercent_ = -1;
    double shownRate_ = 0.;
    bool audioEngineOn_ = false;
    void refreshCpuMeter();
    void setCpuOverload(bool);
    juce::PopupMenu cpuMenu();
    // What the fields last showed, so a frame that changes nothing formats nothing.
    double shownBpm_ = -1;
    BarPosition shownPosition_{0, 0, 0};
    std::uint32_t shownSignature_ = 0; // numerator << 16 | denominator
    BarPosition shownLoopStart_{0, 0, 0}, shownLoopLength_{-1, 0, 0};
};
} // namespace adi::ui
