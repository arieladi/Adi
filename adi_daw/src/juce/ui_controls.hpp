// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The shared controls (DF-W24 step 3; ADR-0244 d2; collab/window/design/language.png parts B, C
// and D, drawn by collab/window/design/src/lib.js): one painter for each control the window draws,
// used by every surface (the track rows, the Mixer, the Device View, the Clip View, the Browser,
// the dialogs) and by LiveLook for JUCE's own controls. Colours from the theme, sizes from the
// density (adi/ui/theme.hpp, density.hpp, read through look::); a layout gives each its bounds.
#pragma once
#include "ui_look.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
namespace adi::settings { class AppSettings; }
namespace adi::ui {
class ValueEntry;

// Keyboard and screen-reader access to a button already drawn and hit-tested
// by its parent. Mouse-down and drag handling stay with the painter.
class PaintedButton final : public juce::Button {
  public:
    explicit PaintedButton(const juce::String &title) : juce::Button(title) {
        setTitle(title);
        setWantsKeyboardFocus(true);
        setInterceptsMouseClicks(false, false);
    }
    std::function<juce::String()> currentHelp;
    juce::String getTooltip() override {
        return currentHelp ? currentHelp() : juce::Button::getTooltip();
    }
    void paintButton(juce::Graphics &g, bool, bool) override {
        if (hasKeyboardFocus(false)) {
            g.setColour(look::focus);
            g.drawRect(getLocalBounds());
        }
    }
    bool keyPressed(const juce::KeyPress &key) override {
        if (key != juce::KeyPress::returnKey)
            return juce::Button::keyPressed(key);
        if (auto action = onClick)
            action();
        return true;
    }
};

// The one movement threshold for a press that may become a drag (the Arrangement's clips and time, the
// Note Editor, the value sliders): the pointer must have moved this far from where it was pressed. JUCE's
// own mouseWasDraggedSinceMouseDown() also turns true after a held press, so a click with a 1 px slip
// would count as a drag.
inline constexpr float kDragSlop = 4.f;
inline bool movedPastSlop(const juce::MouseEvent &e) noexcept {
    return e.position.getDistanceFrom(e.mouseDownPosition) >= kDragSlop;
}

// Set stepped ranges here for both JUCE sliders and ValueSlider. Keep the step's decimal
// precision in the value that listeners receive, independent of the slider's text format.
double roundSliderStep(double snapped, double interval) noexcept;
void setSliderRange(juce::Slider &, double minimum, double maximum, double interval,
                    juce::NormalisableRange<double>::ValueRemapFunction fromPosition = {},
                    juce::NormalisableRange<double>::ValueRemapFunction toPosition = {});

// Numeric controls share input mechanics. Their range, presentation, units and
// commit callbacks still belong to the control's existing owner.
class ValueSlider : public juce::Slider, private juce::Timer {
  public:
    ValueSlider();
    ~ValueSlider() override;
    void enableValueEdits(std::optional<double> defaultValue, double step = 0.);
    void setValueDefault(std::optional<double> value) noexcept { default_ = value; }
    void applyInputSettings(const settings::AppSettings &settings) noexcept { settings_ = &settings; }
    void setInputSettingsSource(std::function<const settings::AppSettings &()> source) { settingsSource_ = std::move(source); }
    void setTypedEntryOnClick(bool enabled) noexcept { entryOnClick_ = enabled; }
    void setAllowsFocuslessClickEntry(bool enabled) noexcept { focuslessClickEntry_ = enabled; }
    bool resetValue();
    bool setValueAsEdit(double);
    bool resetting() const noexcept { return resetting_; }
    bool isDiscreteEdit() const noexcept { return discrete_; }
    bool isValueDragging() const noexcept { return drag_ != nullptr; }
    // Opt in when onDragEnd can discard the preview. Mixer strips route Escape themselves.
    void enableDragEscape() noexcept { dragEscape_ = true; }
    bool cancelValueDrag();
    void commitOnRelease(std::function<void()>);
    bool isCancellingDrag() const noexcept { return cancellingDrag_; }
    bool isPointerDrag() const noexcept { return pressed_ && moved_; }
    static double fineScale(const juce::ModifierKeys &mods) noexcept { return mods.isShiftDown() ? .1 : 1.; }
    // Never warp an absolute pen/stylus cursor even before Pen Tablet Mode is toggled in Settings.
    static bool allowsUnboundedMouseDrag(bool penTabletMode, bool isPen, bool canDoUnbounded) noexcept {
        return !penTabletMode && !isPen && canDoUnbounded;
    }

    std::function<juce::Rectangle<int>()> valueEntryBounds;
    std::function<void(juce::juce_wchar)> onValueEntry;
    std::function<void()> onValueFocus;
    std::function<bool()> allowValueReset, onValueReset;
    std::function<bool(double)> onValueStep;
    std::function<bool(const juce::KeyPress &)> beforeValueKey;

    bool keyPressed(const juce::KeyPress &) override;
    void lookAndFeelChanged() override;
    void mouseDown(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    void mouseDoubleClick(const juce::MouseEvent &) override;

  private:
    class DragNotification;
    enum class DragAxis { Horizontal, Vertical, Both, Rotary };
    enum class SliderMode { Relative, Jump, Touch, Ramp };
    struct FineKeyValue { double target, displayed; };
    void timerCallback() override;
    void cancelClickAction() noexcept;
    void giveValueFocus();
    void openValueEntry(juce::juce_wchar first);
    void startValueDrag();
    void applyDragProportion(double next);
    bool discreteEdit(bool reset, const std::function<bool()> &change);
    bool isResetClick(const juce::ModifierKeys &) const;
    bool opensOnClick() const;
    juce::Label *valueLabel() const noexcept;
    void configureValueLabel();
    const settings::AppSettings *inputSettings() const;
    double proportionAt(juce::Point<float>) const;
    double mouseDelta(juce::Point<float> point, juce::Point<float> screen) const;

    const settings::AppSettings *settings_ = nullptr;
    std::function<const settings::AppSettings &()> settingsSource_;
    std::optional<double> default_, jumpTo_, rampTo_, clickValue_;
    std::optional<FineKeyValue> fineKeyValue_;
    std::unique_ptr<ValueEntry> valueEntry_;
    std::unique_ptr<DragNotification> drag_;
    std::optional<juce::MouseInputSource> unboundedMouse_;
    juce::Point<float> lastScreen_, downLocal_, downScreen_, downCentreScreen_;
    DragAxis axis_ = DragAxis::Horizontal;
    double step_ = 0., proportion_ = 0., rampFine_ = 1., dragStartValue_ = 0.;
    bool dragEscape_ = false, cancellingDrag_ = false;
    bool editsEnabled_ = false, entryOnClick_ = false;
    bool pressed_ = false, moved_ = false, touchAccepted_ = true, positionalDrag_ = false;
    bool clickEntry_ = false, labelEntry_ = false, focuslessClickEntry_ = false;
    bool resetting_ = false, discrete_ = false, penTablet_ = false;
};
} // namespace adi::ui

namespace adi::ui::controls {
// Opt in only for controls whose glyph does not already name the action.
inline const juce::Identifier iconTooltip{"adiIconTooltip"};

// A control with an external context menu must not start a value gesture on a
// popup press. A primary press still owns its drag and release when modifiers
// change during the gesture.
template <class Control> class PrimaryMouseControl : public Control {
  public:
    using Control::Control;
    void mouseDown(const juce::MouseEvent &e) override {
        primary_ = !e.mods.isPopupMenu();
        if (primary_)
            Control::mouseDown(e);
    }
    void mouseDrag(const juce::MouseEvent &e) override {
        if (primary_)
            Control::mouseDrag(e);
    }
    void mouseUp(const juce::MouseEvent &e) override {
        if (primary_)
            Control::mouseUp(e);
        primary_ = false;
    }
    void mouseDoubleClick(const juce::MouseEvent &e) override {
        if (!e.mods.isPopupMenu())
            Control::mouseDoubleClick(e);
    }

  private:
    bool primary_ = false;
};
// A button's state, as part B shows them left to right; and disabled while on, its lit colour dimmed
// (a Settings switch of another scope).
enum class ButtonState { Rest, Over, Pressed, On, OnRecord, OnValue, Disabled, DisabledOn };
// The state from what JUCE knows: lit (and how), the pointer over it, pressed, enabled.
enum class Lit { Accent, Record, Value };
ButtonState stateOf(bool on, bool over, bool down, bool enabled, Lit lit = Lit::Accent) noexcept;
// A button: a rounded box in its state's colours, its label (or nothing) centred in it.
void button(juce::Graphics &, juce::Rectangle<float>, ButtonState, const juce::String &label = {},
            float fontSize = look::fontBody);
// A round button (the Status Bar's and the Browser's, a selector): the button's colours in a circle.
void roundButton(juce::Graphics &, juce::Rectangle<float>, ButtonState);
// The colour a button's label or glyph takes in a state: the ink on a lit button.
juce::Colour labelColour(ButtonState) noexcept;
// A rounded group (part B: related buttons share one), and the line between two of its buttons.
void group(juce::Graphics &, juce::Rectangle<float>);
void separator(juce::Graphics &, float x, float top, float height);
// A lit cell inside a group (the playing transport, an on switch in the Control Bar).
void groupCell(juce::Graphics &, juce::Rectangle<float>, juce::Colour fill);
void drawTrackTitle(juce::Graphics &, juce::Rectangle<int>, const juce::String &title, bool stale);
// The snowflake shown beside a frozen track's name.
void frozenTrackBadge(juce::Graphics &, juce::Rectangle<float>);
// ADR-0289. The origin includes the one-pixel rim.
void automationMark(juce::Graphics &, juce::Point<int> origin, bool overridden = false);
juce::Point<int> rotaryMarkOrigin(juce::Rectangle<int> slider) noexcept;
juce::Point<int> knobMarkOrigin(juce::Point<float> centre, float outerRadius) noexcept;
// The ring knob (part C): the value is the ring. `radius` from look::knobSmall, knobMedium or
// knobLarge, or the knob's bounds.
struct KnobLook {
    bool fromCentre = false;     // a two-sided knob (pan) fills its ring from the middle
    bool automated = false;      // ADR-0289, at 10:30
    bool disabled = false;       // grey
    bool over = false;           // the pointer over it: a lighter dial
    std::optional<std::pair<float, float>> modulation; // a second arc outside the ring, 0 to 1
    std::optional<juce::Colour> colour;                 // the second colour; the value's otherwise
};
void ringKnob(juce::Graphics &, juce::Point<float> centre, float radius, float value, const KnobLook & = {});
// The ring's width for a radius, as the sheet's.
float ringWidth(float radius) noexcept;
// A value box (part D): a dark well, its value's part filled in the value's colour, its text.
void valueBox(juce::Graphics &, juce::Rectangle<float>, const juce::String &text,
              std::optional<float> fill = std::nullopt, float fontSize = look::fontBody);
// A chooser: a control-coloured box, its text at the left and the arrow at the right; a disabled
// one keeps its text, dim.
void chooser(juce::Graphics &, juce::Rectangle<float>, const juce::String &text, float fontSize = look::fontBody,
             bool enabled = true);
// One of several (part D's one-of-three): a group with the lit one in the accent.
void oneOf(juce::Graphics &, juce::Rectangle<float>, const juce::StringArray &labels, int lit,
           float fontSize = look::fontBody);
// Where each of `count` equal choices sits inside a box (the tabs'); and where each of a one-of's
// labels sits, each as wide as it wants, for hit tests.
juce::Rectangle<float> oneOfCell(juce::Rectangle<float>, int count, int index) noexcept;
juce::Rectangle<float> oneOfCell(juce::Rectangle<float>, const juce::StringArray &labels, int index,
                                 float fontSize = look::fontBody);
// A switch: a pill track, its knob at the right and the track lit when on.
void toggleSwitch(juce::Graphics &, juce::Rectangle<float>, bool on, bool enabled = true);
// Tabs: a ground, the chosen tab raised, the others dim.
void tabs(juce::Graphics &, juce::Rectangle<float>, const juce::StringArray &labels, int current,
          float fontSize = look::fontField);
juce::Rectangle<float> tabCell(juce::Rectangle<float>, int count, int index) noexcept;
} // namespace adi::ui::controls
