// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_controlbar.hpp"
#include "adi/ui/cue_edits.hpp"
#include "adi/ui/clip_edits.hpp"
#include "adi/ui/scales.hpp"
#include "ui_look.hpp"
#include "ui_shell.hpp"
#include "ui_value_entry.hpp"
#include "adi/ui/tempo_edits.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <span>
#include <utility>
namespace adi::ui {
namespace {
using G = BarItem::Glyph;
enum class VolumeTarget { Metronome, Cue };
// The level row's typed field. While it has the keyboard itself (a click into it gives it that), Return keeps
// the value and Escape leaves it; losing the keyboard leaves it too, keeping the old value, as a value
// slider's typed entry does. JUCE's own onReturnKey and onFocusLost arrive later as posted messages; these
// act at once, as the row's own keys do.
class LevelEntry final : public juce::TextEditor {
  public:
    std::function<void()> onKeep, onLeave;
    bool keyPressed(const juce::KeyPress &key) override {
        if (key == juce::KeyPress::returnKey || key == juce::KeyPress::escapeKey) {
            if (const auto act = key == juce::KeyPress::returnKey ? onKeep : onLeave)
                act();
            return true;
        }
        return juce::TextEditor::keyPressed(key);
    }
    void focusGained(FocusChangeType cause) override {
        juce::TextEditor::focusGained(cause);
        keys_ = true;
    }
    void focusLost(FocusChangeType cause) override {
        keys_ = false;
        juce::TextEditor::focusLost(cause);
        if (isVisible() && onLeave)
            onLeave();
    }
    void visibilityChanged() override {
        juce::TextEditor::visibilityChanged();
        if (!isVisible())
            keys_ = false; // a hidden field holds no keys, and opens again without them
    }
    // The field has the keyboard itself (a click into it gave it that).
    bool holdsKeys() const noexcept { return keys_; }

  private:
    bool keys_ = false;
};
// A level row of the Metronome menu: the Metronome level or Cue Volume. Its value is dragged, stepped or typed
// in the row itself, as Live does; the menu stays open and no other window opens. The menu's window takes no
// keyboard focus, so it hands the row the keys while the row is highlighted, and the row passes them on to
// its own field while a value is being typed.
class MetronomeVolumeRow final : public juce::PopupMenu::CustomComponent, private juce::Timer {
  public:
    MetronomeVolumeRow(AdiRootComponent &root, VolumeTarget target, double level)
        : CustomComponent(false), shown_(level), steps_(target == VolumeTarget::Metronome) {
        const bool cue = target == VolumeTarget::Cue;
        const char *title = cue ? "Cue Volume" : "Metronome";
        floor_ = cue ? kCueFloorDb : kMetronomeMinLevelDb;
        ceiling_ = cue ? kCueTopDb : kMetronomeMaxLevelDb;
        label_.setText(title, juce::dontSendNotification);
        label_.setColour(juce::Label::textColourId, look::text);
        slider_.setTitle(title);
        slider_.setSliderStyle(juce::Slider::LinearHorizontal);
        slider_.setTextBoxStyle(juce::Slider::TextBoxRight, true, 60, 22);
        setSliderRange(slider_, floor_, ceiling_, .01);
        slider_.setSkewFactor(2.27);
        slider_.setSliderSnapsToMousePosition(false);
        slider_.enableValueEdits(0., 1.);
        slider_.enableDragEscape();
        slider_.applyInputSettings(root.commandSettings());
        // The click's floor is silence (ADR-0278 d12), so it reads -inf as Cue Volume's does.
        slider_.textFromValueFunction = [cue](double db) {
            if (cue)
                return db <= kCueFloorDb ? juce::String("-inf") : juce::String(db, 1) + " dB";
            return db <= kMetronomeMinLevelDb ? juce::String("-inf dB") : juce::String(db, 1) + " dB";
        };
        slider_.setValue(std::max(floor_, level), juce::dontSendNotification);
        shown_ = slider_.getValue();
        const auto safe = juce::Component::SafePointer<AdiRootComponent>(&root);
        write_ = [safe, cue](double db, bool undoable) {
            return safe && (cue ? safe->setCueVolume(db, undoable) : safe->setMetronomeLevel(db));
        };
        const auto commit = [this] {
            const double db = slider_.getValue();
            if (std::abs(shown_ - db) < 1e-9)
                return;
            if (write_(db, slider_.isDiscreteEdit()))
                shown_ = db;
            else
                slider_.setValue(shown_, juce::dontSendNotification);
        };
        slider_.onDragEnd = [this, commit] { if (!slider_.isCancellingDrag()) commit(); };
        slider_.onValueChange = [this, commit] {
            if (!slider_.isValueDragging() && !slider_.isDiscreteEdit())
                commit();
        };
        slider_.onValueEntry = [this](juce::juce_wchar first) { beginEntry(first); };
        slider_.beforeValueKey = [this](const juce::KeyPress &key) {
            return entry_.isVisible() && keyPressed(key);
        };
        entry_.setTitle(title);
        entry_.setJustification(juce::Justification::centred);
        entry_.setIndents(4, 2);
        entry_.setFont(look::font(look::fontBody));
        entry_.onKeep = [this] { finishEntry(); };
        entry_.onLeave = [this] { leaveEntry(); };
        addAndMakeVisible(label_);
        addAndMakeVisible(slider_);
        addChildComponent(entry_);
    }
    void getIdealSize(int &width, int &height) override {
        width = 284;
        height = 30;
    }
    // The row's value keys, as on any value field: Enter and a typed character open typed entry in the row,
    // Delete resets (as a double-click and Ctrl/Cmd+click do, ADR-0278 d11), and on the Metronome level Up and Down (Shift finer) step it. Other keys stay the menu's.
    // Cue Volume's arrows still move through the menu: whether its changes are undo steps waits for a reading
    // in Live. While a value is being typed every key is the field's: Enter keeps it, Escape leaves it (and
    // the menu open).
    bool keyPressed(const juce::KeyPress &key) override {
        const auto code = key.getKeyCode();
        if (entry_.isVisible()) {
            if (code == juce::KeyPress::returnKey)
                finishEntry();
            else if (code == juce::KeyPress::escapeKey)
                leaveEntry();
            else
                (void)entry_.keyPressed(key);
            return true;
        }
        if (code == juce::KeyPress::escapeKey && slider_.cancelValueDrag())
            return true;
        const auto mods = key.getModifiers();
        const bool step = steps_ && (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey) &&
                          !mods.isAltDown() && !mods.isCtrlDown() && !mods.isCommandDown();
        return (step || code == juce::KeyPress::returnKey || code == juce::KeyPress::deleteKey ||
                code == juce::KeyPress::backspaceKey || valueEntryStart(key) != 0) && slider_.keyPressed(key);
    }
    void resized() override {
        auto bounds = getLocalBounds().reduced(8, 2);
        label_.setBounds(bounds.removeFromLeft(112));
        slider_.setBounds(bounds);
        entry_.setBounds(bounds.reduced(0, 2));
    }

  private:
    // Typed entry, in the row: the value as it reads (all of it selected, so typing replaces it), or the
    // character that started it.
    void beginEntry(juce::juce_wchar first) {
        entry_.setText(first == 0 ? slider_.getTextFromValue(shown_) : juce::String::charToString(first), false);
        entry_.setVisible(true);
        if (first == 0)
            entry_.selectAll();
        else
            entry_.moveCaretToEnd();
        // The menu moves its highlight to another row as the pointer goes there, and then hands that row
        // the keys: the field leaves, as it does on losing the keyboard, rather than staying open here. A
        // field that has the keyboard itself keeps it, and stays, until it loses the keyboard.
        highlightSeen_ = isItemHighlighted();
        startTimer(50);
    }
    void leaveEntry() {
        stopTimer();
        entry_.setVisible(false);
    }
    void timerCallback() override {
        if (!entry_.isVisible()) {
            stopTimer();
        } else if (isItemHighlighted()) {
            highlightSeen_ = true;
        } else if (highlightSeen_ && !entry_.holdsKeys()) {
            leaveEntry();
        }
    }
    void finishEntry() {
        auto input = entry_.getText().trim();
        if (input.endsWithIgnoreCase("dB"))
            input = input.dropLastCharacters(2).trim();
        const auto db = input.equalsIgnoreCase("-inf") ? std::optional{floor_} : valueNumber(input);
        if (!db) {
            entry_.selectAll();
            return;
        }
        const double value = slider_.getNormalisableRange().snapToLegalValue(*db);
        if (!write_(value, true)) {
            entry_.selectAll();
            return;
        }
        leaveEntry();
        slider_.setValue(value, juce::dontSendNotification);
        shown_ = slider_.getValue();
    }
    juce::Label label_;
    ValueSlider slider_;
    LevelEntry entry_;
    bool highlightSeen_ = false; // the row has been highlighted since its field opened
    std::function<bool(double, bool)> write_;
    double floor_ = 0., ceiling_ = 0.;
    double shown_;
    bool steps_;
};

void paintGlyph(juce::Graphics &g, G kind, juce::Rectangle<float> r, juce::Colour c) {
    g.setColour(c);
    const float cx = r.getCentreX(), cy = r.getCentreY();
    const float s = std::min(r.getWidth(), r.getHeight());
    juce::Path p;
    switch (kind) {
    case G::Scale:
        for (int i = 0; i < 3; ++i)
            g.fillRect(cx - 6.f + static_cast<float>(i) * 4.f, cy + 2.f - static_cast<float>(i) * 4.f, 5.f, 3.f);
        break;
    case G::Play:
        p.addTriangle(cx - s * 0.32f, cy - s * 0.4f, cx + s * 0.4f, cy, cx - s * 0.32f,
                      cy + s * 0.4f);
        g.fillPath(p);
        break;
    case G::Stop:
        g.fillRect(juce::Rectangle<float>(s * 0.68f, s * 0.68f).withCentre({cx, cy}));
        break;
    case G::Record:
        g.fillEllipse(juce::Rectangle<float>(s * 0.72f, s * 0.72f).withCentre({cx, cy}));
        break;
    case G::Overdub:
        g.fillRect(cx - 5, cy - 0.75f, 10.f, 1.5f);
        g.fillRect(cx - 0.75f, cy - 5, 1.5f, 10.f);
        break;
    case G::Follow:
        g.fillRect(cx - 8, cy - 0.75f, 7.f, 1.5f);
        p.addTriangle(cx - 2, cy - 3.5f, cx + 2, cy, cx - 2, cy + 3.5f);
        g.fillPath(p);
        for (int i = 0; i < 2; ++i)
            g.fillRect(cx + 3.f + static_cast<float>(i) * 3.f, cy - 0.75f, 2.f, 1.5f);
        break;
    case G::Undo:
    case G::Redo: {
        const float direction = kind == G::Undo ? -1.f : 1.f;
        p.startNewSubPath(cx - 5 * direction, cy + 4);
        p.quadraticTo(cx - 5 * direction, cy - 2, cx - direction, cy - 2);
        p.lineTo(cx + 5 * direction, cy - 2);
        p.startNewSubPath(cx + 2 * direction, cy - 5);
        p.lineTo(cx + 5 * direction, cy - 2);
        p.lineTo(cx + 2 * direction, cy + 1);
        g.strokePath(p, juce::PathStrokeType(1.3f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        break;
    }
    case G::Metronome:
        g.drawEllipse(juce::Rectangle<float>(7, 7).withCentre({cx - 10, cy}), 1.2f);
        g.fillEllipse(juce::Rectangle<float>(7, 7).withCentre({cx - 1, cy}));
        break;
    case G::NudgeDown:
    case G::NudgeUp:
        for (int i = 0; i < 4; ++i)
            g.fillRect(cx - 5.f + static_cast<float>(i) * 3.f, cy - 5, 1.2f, 10.f);
        if (kind == G::NudgeUp)
            g.fillRect(cx + 5.f, cy - 5, 1.2f, 10.f);
        break;
    case G::AutomationArm:
        g.drawEllipse(juce::Rectangle<float>(5, 5).withCentre({cx - 3, cy + 3}), 1.2f);
        g.drawEllipse(juce::Rectangle<float>(5, 5).withCentre({cx + 3, cy - 3}), 1.2f);
        g.drawLine(cx - 1.5f, cy + 1.5f, cx + 1.5f, cy - 1.5f, 1.2f);
        break;
    case G::ReEnable:
        g.fillRect(cx - 3, cy - 0.75f, 8.f, 1.5f);
        p.addTriangle(cx - 6, cy, cx - 2, cy - 3.5f, cx - 2, cy + 3.5f);
        g.fillPath(p);
        break;
    case G::Capture:
        for (float d : {-5.f, 3.f}) {
            g.fillRect(cx + d, cy - 5, 2.f, 1.2f);
            g.fillRect(cx + d, cy + 3.8f, 2.f, 1.2f);
        }
        g.fillRect(cx - 5, cy - 5, 1.2f, 3.f);
        g.fillRect(cx + 3.8f, cy - 5, 1.2f, 3.f);
        g.fillRect(cx - 5, cy + 2, 1.2f, 3.f);
        g.fillRect(cx + 3.8f, cy + 2, 1.2f, 3.f);
        break;
    case G::SessionRecord:
        g.drawEllipse(juce::Rectangle<float>(9, 9).withCentre({cx, cy}), 1.4f);
        break;
    case G::PunchIn:
    case G::PunchOut: {
        const float dir = kind == G::PunchIn ? 1.f : -1.f;
        p.startNewSubPath(cx - 6 * dir, cy + 4);
        p.lineTo(cx - 1 * dir, cy + 4);
        p.lineTo(cx + 2 * dir, cy - 4);
        p.lineTo(cx + 6 * dir, cy - 4);
        g.strokePath(p, juce::PathStrokeType(1.3f));
        break;
    }
    case G::Loop:
        p.addRoundedRectangle(cx - 6, cy - 4, 12, 7, 2.f);
        g.strokePath(p, juce::PathStrokeType(1.3f));
        g.fillRect(cx - 1, cy + 2, 2.f, 3.f);
        break;
    case G::Draw:
        p.startNewSubPath(cx - 5, cy + 5);
        p.lineTo(cx + 4, cy - 4);
        g.strokePath(p, juce::PathStrokeType(2.2f));
        g.fillRect(cx - 6, cy + 4.5f, 3.f, 1.2f);
        break;
    case G::Keyboard:
        g.drawRect(juce::Rectangle<float>(12, 10).withCentre({cx, cy}), 1.f);
        for (int i = 0; i < 3; ++i)
            g.fillRect(cx - 4.f + static_cast<float>(i) * 3.5f, cy - 5, 1.2f, 6.f);
        break;
    case G::None:
        break;
    }
}
juce::String formatPosition(BarPosition at, const char *separator) {
    return juce::String(at.bar) + separator + juce::String(at.beat) + separator + juce::String(at.sixteenth);
}
} // namespace
std::int64_t adjustedPosition(std::int64_t tick, const std::vector<textproj::Meter> &meters, int part, int steps) {
    if (part == 0) {
        auto at = barPosition(tick, meters);
        at.bar = std::max<std::int64_t>(1, at.bar + steps);
        if (const auto to = tickOf(at, meters))
            return *to;
        // A shorter or fragmentary bar might not contain the original beat.
        return tickOf({at.bar, 1, 1}, meters).value_or(tick);
    }
    if (part == 2)
        return std::max<std::int64_t>(0, tick + steps * (textproj::kWhole / 16));

    const bool forward = steps > 0;
    for (int i = 0; i < std::abs(steps); ++i) {
        const auto &meter = meterAt(forward ? tick : std::max<std::int64_t>(0, tick - 1), meters);
        const auto beat = textproj::kWhole / meter.denominator;
        if (forward) {
            const auto next = std::upper_bound(meters.begin(), meters.end(), tick,
                                               [](auto at, const auto &m) { return at < m.start_ticks; });
            tick = next == meters.end() ? tick + beat : std::min(tick + beat, next->start_ticks);
        } else {
            tick = std::max(meter.start_ticks, tick - beat);
        }
    }
    return tick;
}
BarItem::BarItem(const juce::String &t, Glyph gl, bool b, bool d)
    : juce::Button(t), text(t), glyph(gl), boxed(b), dropdown(d) {}
void BarItem::setText(const juce::String &t) {
    if (t != text) {
        text = t;
        repaint();
    }
}
void BarItem::setCpuLevels(int average, int current) {
    if (averageLevel_ == average && currentLevel_ == current)
        return;
    averageLevel_ = average;
    currentLevel_ = current;
    repaint();
}
void BarItem::clicked(const juce::ModifierKeys &modifiers) {
    if (onModifiedClick)
        onModifiedClick(modifiers);
}
void BarItem::mouseDown(const juce::MouseEvent &event) {
    dropdownPress_ = onDropdown && (event.mods.isPopupMenu() || event.x >= getWidth() - 10);
    if (dropdownPress_) {
        onDropdown();
        return;
    }
    if (onHold && isEnabled() && !event.mods.isPopupMenu() && !event.mods.isRightButtonDown() && !event.mods.isMiddleButtonDown()) {
        held_ = true;
        onHold(true);
    }
    juce::Button::mouseDown(event);
}
void BarItem::mouseUp(const juce::MouseEvent &event) {
    if (dropdownPress_) {
        dropdownPress_ = false;
        return;
    }
    if (held_) {
        held_ = false;
        if (onHold)
            onHold(false);
    }
    juce::Button::mouseUp(event);
}
void BarItem::enablementChanged() {
    juce::Button::enablementChanged();
    if (held_ && !isEnabled()) {
        held_ = false;
        if (onHold)
            onHold(false);
    }
}
void BarItem::visibilityChanged() {
    juce::Button::visibilityChanged();
    if (held_ && !isShowing()) {
        held_ = false;
        if (onHold)
            onHold(false);
    }
}
void BarItem::paintButton(juce::Graphics &g, bool over, bool down) {
    auto r = getLocalBounds().toFloat();
    if (boxed) {
        auto fill = getToggleState() ? (glyph == Glyph::Scale ? look::scaleColour() : look::accent) : look::field;
        if (pausedFollow && getToggleState())
            fill = fill.darker(.3f);
        if (down)
            fill = fill.darker(0.15f);
        else if (over)
            fill = fill.brighter(0.06f);
        g.setColour(fill);
        if (workspaceSegment)
            g.fillRoundedRectangle(r, look::radiusControl);
        else
            g.fillRect(r);
    }
    if (averageLevel_ >= 0 || currentLevel_ >= 0) {
        g.setColour(look::accent.withAlpha(.5f));
        const auto fillLevel = [&](juce::Rectangle<float> row, int percent) {
            g.fillRect(row.withWidth(row.getWidth() * static_cast<float>(std::min(percent, 100)) / 100.f));
        };
        auto area = r;
        if (averageLevel_ >= 0 && currentLevel_ >= 0) {
            // Leave one row between the two readings even when the levels coincide.
            fillLevel(area.removeFromTop(std::floor(r.getHeight() * .5f)), averageLevel_);
            area.removeFromTop(1.f);
        }
        fillLevel(area, currentLevel_ >= 0 ? currentLevel_ : averageLevel_);
    }
    auto content = r;
    if (dropdown) {
        look::triangle(g, {r.getRight() - 9, r.getCentreY() - 2.f, 4, 6},
                       juce::MathConstants<float>::halfPi, look::text);
        content = r.withTrimmedRight(10);
    }
    if (glyph != Glyph::None) {
        const auto colour = countIn_ ? look::play.withMultipliedAlpha(pulse_ ? 1.f : .35f) :
            !isEnabled() ? look::text.withMultipliedAlpha(.4f) :
            getToggleState() ? (boxed ? look::ink : look::accent) : look::text;
        paintGlyph(g, glyph, content, colour);
    }
    if (text.isNotEmpty()) {
        g.setColour(boxed && getToggleState() ? look::ink : look::text);
        g.setFont(look::font(look::fontBody));
        g.drawText(text, content, juce::Justification::centred);
    }
    if (automationLed || overloadLed) {
        // Live 12's figure: a red dot with a dark rim in the corner (its size to be measured).
        const float y = overloadLed ? r.getCentreY() - 2.5f : r.getY() + 2.f;
        const juce::Rectangle<float> led(r.getX() + 2.f, y, 5.f, 5.f);
        g.setColour(look::recordLed);
        g.fillEllipse(led);
        g.setColour(look::separator);
        g.drawEllipse(led, .8f);
    }
    if (ring_) {
        g.setColour(look::accent);
        g.drawRect(getLocalBounds(), 1);
    }
}
void BarItem::setCountInPulse(bool counting, bool downbeat) {
    if (countIn_ == counting && pulse_ == downbeat) return;
    countIn_ = counting;
    pulse_ = downbeat;
    repaint();
}
void BarItem::focusGained(FocusChangeType cause) {
    ring_ = cause != focusChangedByMouseClick;
    if (onFocus)
        onFocus();
    juce::Button::focusGained(cause);
}
void BarItem::focusLost(FocusChangeType cause) {
    ring_ = false;
    juce::Button::focusLost(cause);
}
BarValue::BarValue(const juce::String &value, char separator, int parts, bool wholeBpmDrag)
    : text(value), separator_(separator), parts_(parts) {
    setMouseClickGrabsKeyboardFocus(true);
    setSliderStyle(juce::Slider::RotaryVerticalDrag);
    setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    // A tempo drag steps by one BPM every three pixels, including over the decimals.
    setSliderRange(*this, -2048., 2048., wholeBpmDrag ? 1. : .001);
    setMouseDragSensitivity(wholeBpmDrag ? 3 * 4096 : 16384);
    setSliderSnapsToMousePosition(false);
    setScrollWheelEnabled(false);
    enableValueEdits(std::nullopt, 1.);
    setTypedEntryOnClick(true);
    enableDragEscape();
    onDragStart = [this] { setValue(0., juce::dontSendNotification); };
    onValueChange = [this, wholeBpmDrag] {
        if (isValueDragging() && !isDiscreteEdit() && adjust) {
            preview_ = adjust(wholeBpmDrag ? 0 : part_, getValue(), false);
            repaint();
        }
    };
    onDragEnd = [this, wholeBpmDrag] {
        const auto steps = getValue();
        setValue(0., juce::dontSendNotification);
        preview_.clear();
        repaint();
        if (!isCancellingDrag() && !isDiscreteEdit() && adjust && steps != 0.)
            adjust(wholeBpmDrag ? 0 : part_, steps, true);
    };
    onValueStep = [this](double steps) {
        if (!adjust)
            return false;
        if (separator_ == '/' && std::abs(steps) < 1.) {
            fineRemainder_ += steps;
            if (std::abs(fineRemainder_) < 1. - 1e-9)
                return true;
            steps = std::copysign(1., fineRemainder_);
        }
        fineRemainder_ = 0.;
        adjust(part_, steps, true);
        return true;
    };
}
void BarValue::setText(const juce::String &value) {
    if (text != value) {
        fineRemainder_ = 0.;
        text = value;
        repaint();
    }
}
void BarValue::setCountInPosition(engine::CountInPosition position) noexcept {
    if (position != countIn_) {
        countIn_ = position;
        repaint();
    }
}
float BarValue::partBoundary(int part) const {
    if (part <= 0)
        return 0.f;
    if (part >= parts_)
        return static_cast<float>(getWidth());
    const auto &value = displayText();
    const auto delimiter = static_cast<juce::juce_wchar>(separator_);
    int split = value.indexOfChar(delimiter);
    if (part == 2 && split >= 0)
        split = value.indexOfChar(split + 1, delimiter);
    if (split < 0)
        return static_cast<float>(getWidth()) * static_cast<float>(part) / static_cast<float>(parts_);
    const auto font = look::font(look::fontBody);
    const auto width = [&font](const juce::String &s) { return juce::GlyphArrangement::getStringWidth(font, s); };
    return (static_cast<float>(getWidth()) - width(value) + width(value.substring(0, split)) +
            width(value.substring(0, split + 1))) * .5f;
}
int BarValue::partAt(float x) const {
    int part = 0;
    while (part + 1 < parts_ && x >= partBoundary(part + 1))
        ++part;
    return part;
}
void BarValue::paint(juce::Graphics &g) {
    const auto bounds = getLocalBounds().toFloat();
    auto fill = countIn_.bar < 0 ? juce::Colour(0xff56c4bf) : look::field;
    if (isValueDragging())
        fill = fill.darker(.15f);
    else if (isMouseOver())
        fill = fill.brighter(.06f);
    g.setColour(fill);
    g.fillRect(bounds);
    g.setColour(look::text);
    g.setFont(look::font(look::fontBody));
    if (countIn_.bar < 0) {
        char position[48];
        std::snprintf(position, sizeof(position), "%d.  %d.  %d", countIn_.bar, countIn_.beat, countIn_.sixteenth);
        g.setColour(juce::Colour(0xff193f5a));
        g.drawText(juce::String(position), bounds, juce::Justification::centred);
    } else {
        g.drawText(displayText(), bounds, juce::Justification::centred);
    }
    if (automationLed) {
        g.setColour(look::separator);
        g.fillRect(3, 2, 3, 5);
        g.fillRect(2, 3, 5, 3);
        g.setColour(look::recordLed);
        g.fillRect(4, 3, 1, 3);
        g.fillRect(3, 4, 3, 1);
    }
    if (focusRing_) {
        g.setColour(look::accent);
        g.drawRect(getLocalBounds(), 1);
        const float left = partBoundary(part_) + 2.f, right = partBoundary(part_ + 1) - 2.f;
        g.fillRect(left, static_cast<float>(getHeight() - 3), std::max(0.f, right - left), 1.f);
    }
}
void BarValue::focusGained(FocusChangeType cause) {
    focusRing_ = cause != focusChangedByMouseClick;
    ValueSlider::focusGained(cause);
    if (onValueFocus)
        onValueFocus();
    repaint();
}
void BarValue::focusLost(FocusChangeType cause) {
    focusRing_ = false;
    ValueSlider::focusLost(cause);
    repaint();
}
bool BarValue::stepKey(const juce::KeyPress &key) {
    if (key.getKeyCode() != juce::KeyPress::upKey && key.getKeyCode() != juce::KeyPress::downKey)
        return false;
    return ValueSlider::keyPressed(key);
}
bool BarValue::keyPressed(const juce::KeyPress &key) {
    if (!key.getModifiers().isAnyModifierKeyDown() &&
        (key == juce::KeyPress::leftKey || key == juce::KeyPress::rightKey)) {
        fineRemainder_ = 0.;
        part_ = std::clamp(part_ + (key == juce::KeyPress::rightKey ? 1 : -1), 0, parts_ - 1);
        repaint();
        return true;
    }
    // No reset here (see the fields' wiring): Delete on a focused field does nothing, and is not passed on
    // to delete what is selected in the song.
    if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey)
        return true;
    return ValueSlider::keyPressed(key);
}
void BarValue::mouseDown(const juce::MouseEvent &e) {
    if (isEnabled() && !e.mods.isPopupMenu()) {
        fineRemainder_ = 0.;
        smoothWheel_ = 0.;
        part_ = partAt(e.position.x);
    }
    ValueSlider::mouseDown(e);
}
bool BarValue::wheelAt(float x, const juce::MouseWheelDetails &wheel) {
    if (!isEnabled() || !adjust || isValueDragging() || wheel.deltaY == 0 || wheel.isInertial)
        return false;
    part_ = partAt(x);
    int steps = wheel.deltaY > 0 ? 1 : -1;
    if (wheel.isSmooth) {
        constexpr double kSmoothStep = 0.25;
        if (part_ != smoothWheelPart_ || (smoothWheel_ > 0. && wheel.deltaY < 0.f) ||
            (smoothWheel_ < 0. && wheel.deltaY > 0.f))
            smoothWheel_ = 0.;
        smoothWheelPart_ = part_;
        smoothWheel_ += static_cast<double>(wheel.deltaY);
        steps = static_cast<int>(std::trunc(smoothWheel_ / kSmoothStep));
        if (steps == 0)
            return true;
        smoothWheel_ -= static_cast<double>(steps) * kSmoothStep;
    } else {
        smoothWheel_ = 0.;
    }
    adjust(part_, steps, true);
    repaint();
    return true;
}
void BarValue::mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &wheel) {
    if (!wheelAt(e.position.x, wheel))
        juce::Component::mouseWheelMove(e, wheel);
}
void TransportBar::FieldEditor::bind(BarValue &field, const juce::String &value) {
    field_ = &field;
    initial_ = value;
    setText(value, false);
}
void TransportBar::FieldEditor::finishAdjustment() {
    setVisible(false);
    focusIfShowing(*field_);
}
bool TransportBar::FieldEditor::keyPressed(const juce::KeyPress &key) {
    if (field_ && getText() == initial_ && field_->stepKey(key)) {
        finishAdjustment();
        return true;
    }
    return juce::TextEditor::keyPressed(key);
}
void TransportBar::FieldEditor::mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &wheel) {
    if (field_ && getText() == initial_ && field_->wheelAt(e.position.x, wheel))
        finishAdjustment();
    else
        juce::TextEditor::mouseWheelMove(e, wheel);
}
TransportBar::TransportBar(AdiRootComponent &root) : root_(root) {
    struct Info {
        juce::Component *item;
        const char *title, *tip;
        bool available = true;
    };
    // The Info View's words for each item (ADR-0131), in Live's order.
    const Info infos[] = {
        {&link, "Link", "Unavailable until the app can join a Link session.", false},
        {&tap, "Tap Tempo", "Click once every beat: the tempo follows your clicking."},
        {&tempo, "Tempo", "The tempo at the play location, from 20 to 999 BPM. Drag anywhere to adjust whole BPM. "
                          "Scroll or use Up and Down to adjust whole BPM or hundredths. Click to type."},
        {&nudgeDown, "Phase Nudge Down", "Hold while playing to temporarily slow playback and bring it into phase with another source."},
        {&nudgeUp, "Phase Nudge Up", "Hold while playing to temporarily speed up playback and bring it into phase with another source."},
        {&signature, "Time Signature", "Drag, scroll or use Up and Down to adjust the numerator or denominator "
                                       "at the play location. Click to type a signature such as 3/4."},
        {&metronome, "Metronome", "O toggles the metronome. Its menu sets the click, Count-In, Metronome level and Cue Volume."},
        {&quantize, "Quantization Menu", "Unavailable until Session View can launch clips.", false},
        {&scaleMode, "Scale Mode", "Show or set the scale of selected MIDI clips and the scale for new clips."},
        {&scaleRoot, "Scale Root", "Choose the root note of the scale."},
        {&scaleName, "Scale Name", "Choose the scale for selected and new MIDI clips."},
        {&undo, "Undo", "Nothing to Undo"},
        {&redo, "Redo", "Nothing to Redo"},
        {&follow, "Follow", "The arrangement follows the playhead while it plays. An edit, a "
                            "sideways scroll or a click on the ruler pauses it. Alt+Shift+F "
                            "(Option+Shift+F on the Mac)."},
        {&position, "Arrangement Position", "Drag, scroll or use Up and Down on a number to move the insert marker "
                                            "by bars, beats or sixteenths. Click to type a position such as 5.2.3."},
        {&play, "Play Button", "Starts playback from the insert marker, or stops it. Space."},
        {&stop, "Stop Button", "Stops playback. Press while stopped to return to the start."},
        {&record, "Arrangement Record Button", "Records into the arrangement. F9."},
        {&overdub, "MIDI Arrangement Overdub", "Adds notes to MIDI clips during Arrangement Record."},
        {&automationArm, "Automation Arm", "While on, moving a control during Arrangement Record writes automation."},
        {&reEnable, "Re-Enable Automation", "Lit while a control you moved overrides its automation. "
                                            "Click to follow every envelope again."},
        {&capture, "Capture MIDI", "Turns recently played MIDI into clips."},
        {&sessionRecord, "Session Record Button", "Unavailable until Session View can record clips.", false},
        {&loopStart, "Loop Start/Punch-In Point", "Drag, scroll or use Up and Down on a number to move the loop without changing "
                                   "its length. Click to type a start such as 5.1.1."},
        {&punchIn, "Punch-In", "Records from the loop brace's start."},
        {&loop, "Arrangement Loop", "Loops the arrangement between the loop brace's ends. Ctrl/Cmd+L loops the selection."},
        {&punchOut, "Punch-Out", "Ends the recording at the loop brace's end."},
        {&loopLength, "Loop/Punch-Region Length", "Drag, scroll or use Up and Down on a number to move the loop's end. "
                                     "Click to type a length such as 8.0.0."},
        {&draw, "Draw Mode", "Draws notes and automation with the mouse. B."},
        {&keyboard, "Computer MIDI Keyboard", "Plays MIDI notes from the computer keyboard (M). Z and X change the octave. C and V change velocity."},
        {&key, "Key Map Mode", "Unavailable until controls can be mapped to computer keys.", false},
        {&midi, "MIDI Map Mode", "Select a highlighted control, then move a controller on a Remote input."},
        {&sampleRate, "Sample Rate", "The last sample rate granted by the audio device. Click to open Audio Settings."},
        {&cpu, "CPU Meter", "How much of the audio thread's time is used."},
        {&indicators, "MIDI In", "Lights when MIDI arrives from a port."},
        {&midiOutIndicator, "MIDI Out", "Lights when MIDI is sent to a port."},
        {&arrangementPage, "Arrangement View Selector", "Return to the Arrangement workspace (F4)."},
        {&mix, "Mix View", "Open the channel chains and analysers (F4)."}};
    for (const auto &info : infos) {
        info.item->setTitle(info.title);
        if (auto *tooltip = dynamic_cast<juce::SettableTooltipClient *>(info.item))
            tooltip->setTooltip(juce::String(info.title) + ". " + info.tip);
        if (!info.available) {
            info.item->setEnabled(false);
            info.item->setAlpha(.45f);
        }
        addAndMakeVisible(*info.item);
        // The bar remembers the control that last had the focus.
        const auto remember = [this, item = info.item] { lastFocused_ = item; };
        if (auto *button = dynamic_cast<BarItem *>(info.item))
            button->onFocus = remember;
        else if (auto *field = dynamic_cast<BarValue *>(info.item)) {
            field->setInputSettingsSource([this]() -> const settings::AppSettings & { return root_.commandSettings(); });
            field->onValueFocus = [field, remember] {
                remember();
                focusIfShowing(*field);
            };
            field->onValueEntry = [this, field](juce::juce_wchar first) {
                if (field->onClick)
                    field->onClick();
                if (first != 0 && editing() == field) {
                    fieldEditor.setText(juce::String::charToString(first), false);
                    fieldEditor.moveCaretToEnd();
                }
            };
        }
    }
    sampleRate.setJustificationType(juce::Justification::centred);
    sampleRate.setBorderSize(juce::BorderSize<int>(0));
    sampleRate.setFont(look::font(look::fontBody));
    sampleRate.setVisible(false);
    sampleRate.openSettings = [this] {
        if (root_.openAudioSettings)
            root_.openAudioSettings();
    };
    for (auto *item : {&play, &stop, &record, &follow, &metronome, &loop, &undo, &redo})
        item->getProperties().set(controls::iconTooltip, true);
    undo.setEnabled(false);
    redo.setEnabled(false);
    undo.onClick = [this] { root_.command(AppCommands::Undo); };
    redo.onClick = [this] { root_.command(AppCommands::Redo); };
    play.onClick = [this] { root_.command(AppCommands::PlayStop); };
    stop.onClick = [this] { root_.command(AppCommands::Stop); };
    scaleMode.onClick = [this] { changeScale(!scaleMode.getToggleState(), shownRoot_, shownScale_); };
    scaleRoot.onClick = [this] { scaleMenu(true).showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&scaleRoot)); };
    scaleName.onClick = [this] { scaleMenu(false).showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&scaleName)); };
    follow.onClick = [this] { root_.command(AppCommands::Follow); };
    arrangementPage.workspaceSegment = mix.workspaceSegment = true;
    arrangementPage.onClick = [this] { if (root_.state().mixView) root_.command(AppCommands::ToggleMixView); };
    mix.onClick = [this] { if (!root_.state().mixView) root_.command(AppCommands::ToggleMixView); };
    // The Control Bar's fields have no reset (Live's do not; ADR-0278 d11 lists knobs, faders, sends, the Clip
    // View and Settings): Delete does nothing, Ctrl/Cmd+click is a click, and a double-click types, as a click
    // does, so a habitual double-click never moves the tempo, the meter, the song position or the loop.
    tempo.onClick = [this] { beginTempoEdit(); };
    tempo.adjust = [this](int part, double steps, bool commit) -> juce::String {
        const auto current = root_.current();
        if (!current || !current->tempo)
            return {};
        const auto bpm = current->tempo->bpmAt(root_.timelineTick());
        const auto value = std::clamp(bpm + steps * (part == 0 ? 1. : .01), kMinTempo, kMaxTempo);
        const juce::String text(value, 2);
        if (commit && value != bpm)
            root_.setTempoAtPlay(text.toStdString());
        return text;
    };
    // On the press, so each tap is timed when it lands.
    tap.setTriggeredOnMouseDown(true);
    tap.onClick = [this] { root_.tapTempo(root_.input.ms()); };
    nudgeDown.onHold = [this](bool held) { root_.nudgePhase(held ? -1 : 0); };
    nudgeUp.onHold = [this](bool held) { root_.nudgePhase(held ? 1 : 0); };
    signature.onClick = [this] { beginSignatureEdit(); };
    signature.adjust = [this](int part, double steps, bool commit) -> juce::String {
        const auto current = root_.current();
        if (!current)
            return {};
        const auto &meter = meterAt(root_.timelineTick(), current->meters);
        constexpr std::array<int, 5> denominators{1, 2, 4, 8, 16};
        const int at = static_cast<int>(std::distance(denominators.begin(),
                                                     std::find(denominators.begin(), denominators.end(), meter.denominator)));
        const int wholeSteps = static_cast<int>(steps);
        const int num = part == 0 ? std::clamp(static_cast<int>(meter.numerator) + wholeSteps, 1, 99) : meter.numerator;
        const int den = part == 1 ? denominators[static_cast<std::size_t>(std::clamp(at + wholeSteps, 0, 4))]
                                  : meter.denominator;
        if (commit && (num != meter.numerator || den != meter.denominator))
            root_.setMeterAtPlay((juce::String(num) + "/" + juce::String(den)).toStdString());
        return juce::String(num) + " / " + juce::String(den);
    };
    // The saved metronome, loop, and punch switches light from the snapshot.
    // The loop start and length fields edit the shared brace in Undo (ADR-0269 d9).
    metronome.onClick = [this] { root_.command(AppCommands::Metronome); };
    metronome.onDropdown = [this] {
        metronomeMenu().showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(&metronome));
    };
    punchIn.onClick = [this] { root_.togglePunch(true); };
    loop.onClick = [this] { root_.clickLoopSwitch(); };
    punchOut.onClick = [this] { root_.togglePunch(false); };
    loopStart.onClick = [this] { beginLoopStartEdit(); };
    loopLength.onClick = [this] { beginLoopLengthEdit(); };
    position.onClick = [this] { beginPositionEdit(); };
    position.adjust = [this](int part, double steps, bool commit) { return adjustTime(TimeField::Position, part, steps, commit); };
    loopStart.adjust = [this](int part, double steps, bool commit) { return adjustTime(TimeField::LoopStart, part, steps, commit); };
    loopLength.adjust = [this](int part, double steps, bool commit) { return adjustTime(TimeField::LoopLength, part, steps, commit); };
    addChildComponent(fieldEditor);
    fieldEditor.setJustification(juce::Justification::centred);
    fieldEditor.onReturnKey = [this] {
        if (commit_ && commit_(fieldEditor.getText().toStdString()))
            fieldEditor.setVisible(false);
        else
            fieldEditor.selectAll();
    };
    fieldEditor.onEscapeKey = [this] { fieldEditor.setVisible(false); };
    fieldEditor.onFocusLost = [this] { fieldEditor.setVisible(false); };
    // Live 12 manual 25.4: lit while any automated control's manual value stands in for its
    // envelope; a click follows every envelope again, "on tape". Not an undo step.
    reEnable.onClick = [this] {
        if (!root_.reenableAutomation) {
            root_.say("Re-Enable Automation: no session holds automation to re-enable.");
            return;
        }
        root_.reenableAutomation(); // a refusal says why; the snapshot unlights the switch
    };
    automationArm.onClick = [this] {
        if (!root_.automationArmed || !root_.armAutomation)
            return;
        const bool next = !root_.automationArmed();
        root_.armAutomation(next);
        if (root_.automationArmed() == next) {
            std::string why;
            if (!root_.commands().setAutomationArmed(next, why))
                root_.say(why.empty() ? "Automation Arm could not be saved." : why);
        }
        root_.mark(DirtySet::Transport);
    };
    automationArm.setEnabled(false);
    automationArm.setAlpha(.45f);
    // Live 12 manual 21.1: Arrangement Record records every armed track; F9 is the same command.
    record.onModifiedClick = [this](const juce::ModifierKeys &modifiers) {
        root_.command(modifiers.isShiftDown() ? AppCommands::ArrangementRecordAlternate
                                              : AppCommands::ArrangementRecord);
    };
    draw.onClick = [this] { root_.command(AppCommands::DrawMode); };
    capture.setEnabled(false);
    capture.onClick = [this] {
        const bool playing = root_.playing();
        const auto tick = playing ? root_.timelineTick() : root_.arrangement.geometry.selection.insert;
        if (root_.captureRecentMidi) root_.captureRecentMidi(tick, playing);
    };
    keyboard.onClick = [this] { root_.command(AppCommands::ComputerMidiKeyboard); };
    midi.onClick = [this] { root_.command(AppCommands::MidiMap); };
    // Manual 21.2: MIDI Arrangement Overdub, the window's own switch; it decides what a MIDI recording
    // does to the notes already there.
    overdub.onClick = [this] {
        const bool on = !root_.midiOverdub();
        root_.setMidiOverdub(on);
        overdub.setToggleState(on, juce::dontSendNotification);
        root_.say(on ? "MIDI Arrangement Overdub on: a MIDI recording will add to the notes already there."
                     : "MIDI Arrangement Overdub off: a MIDI recording will replace the notes it records over.");
    };
    // The MIDI Indicators follow the app's input and output activity.
    indicators.onClick = [this] { indicators.setToggleState(root_.midiIn(), juce::dontSendNotification); };
    midiOutIndicator.onClick = [this] { midiOutIndicator.setToggleState(root_.midiOut(), juce::dontSendNotification); };
    onCpuMenu = [this](juce::PopupMenu menu) {
        menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(&cpu));
    };
    cpu.onClick = [this] {
        if (onCpuMenu)
            onCpuMenu(cpuMenu());
    };
}
void TransportBar::resized() {
    // Keep Live's wide positions. At narrower widths reclaim spacing and unavailable
    // controls before hiding working controls, leaving the transport until last.
    enum class Overflow {
        Placeholders, Mapping, MidiActivity, EditTools, LoopRange, Secondary, CpuMeter, Fields, Workspace, Transport
    };
    struct Slot {
        juce::Component &item;
        int width;
        int after;
        Overflow overflow;
    };
    std::array left{
        Slot{link, 43, 2, Overflow::Placeholders}, Slot{tap, 25, 2, Overflow::Secondary},
        Slot{tempo, 41, 4, Overflow::Fields}, Slot{nudgeDown, 17, 2, Overflow::Secondary},
        Slot{nudgeUp, 16, 2, Overflow::Secondary}, Slot{signature, 40, 2, Overflow::Fields},
        Slot{metronome, 40, 2, Overflow::Fields}, Slot{quantize, 45, 2, Overflow::Placeholders},
        Slot{scaleMode, scaleAvailable_ ? 19 : 0, 2, Overflow::Secondary},
        Slot{scaleRoot, scaleAvailable_ ? 52 : 0, 2, Overflow::Secondary},
        Slot{scaleName, scaleAvailable_ ? 91 : 0, 2, Overflow::Secondary},
        Slot{grooveAmount, hasGroove ? 61 : 0, 2, Overflow::Fields},
    };
    std::array middle{
        Slot{follow, 21, 2, Overflow::Secondary}, Slot{position, 82, 18, Overflow::Fields},
        Slot{play, 18, 2, Overflow::Transport}, Slot{stop, 18, 2, Overflow::Transport}, Slot{record, 18, 18, Overflow::Transport},
        Slot{overdub, 17, 1, Overflow::Secondary}, Slot{automationArm, 17, 1, Overflow::Secondary},
        Slot{reEnable, 17, 1, Overflow::EditTools}, Slot{capture, 17, 1, Overflow::EditTools},
        Slot{sessionRecord, 17, 12, Overflow::Placeholders}, Slot{loopStart, 85, 1, Overflow::LoopRange},
        Slot{punchIn, 20, 1, Overflow::Fields}, Slot{loop, 21, 1, Overflow::Workspace},
        Slot{punchOut, 20, 1, Overflow::Fields}, Slot{loopLength, 85, 2, Overflow::LoopRange},
        Slot{undo, 18, 2, Overflow::Transport}, Slot{redo, 18, 2, Overflow::Transport},
    };
    const int segment = look::workspaceSegmentWidth;
    // SC-592: Sample Rate follows MIDI Map. It yields space with the mapping buttons.
    const int rateWidth = shownRate_ > 0. ? 56 : 0;
    std::array right{
        Slot{arrangementPage, segment, 0, Overflow::Workspace}, Slot{mix, segment, look::gap, Overflow::Workspace},
        Slot{draw, 17, 2, Overflow::EditTools}, Slot{keyboard, 17, 2, Overflow::EditTools}, Slot{key, 26, 1, Overflow::Mapping},
        // Live's first activity light sits between Key and MIDI, leaving room after CPU for overload.
        Slot{indicators, 10, 1, Overflow::MidiActivity}, Slot{midi, 28, 2, Overflow::Mapping},
        Slot{sampleRate, rateWidth, 2, Overflow::Mapping}, Slot{cpu, 58, 30, Overflow::CpuMeter},
        Slot{midiOutIndicator, 18, 0, Overflow::MidiActivity},
    };
    const auto widthOf = [](std::span<const Slot> group) {
        int width = 0;
        for (const auto &slot : group)
            if (slot.width > 0)
                width += slot.width + slot.after;
        return width;
    };
    const int width = getWidth(), leftMargin = 8 + leftRoom_;
    // Keep the CPU and activity lights anchored when the rate appears or disappears.
    const int rightMargin = 223 + (rateWidth > 0 ? rateWidth + 2 : 0) - (widthOf(right) - 2 * segment);
    int leftGap = 20;
    const auto middleMinimum = [&] { return leftMargin + widthOf(left) + leftGap; };
    const auto middlePreferred = [&] { return std::max(middleMinimum(), width / 2 - 297); };
    const auto middleMaximum = [&] { return width - rightRoom_ - rightMargin - widthOf(right) - look::gap - widthOf(middle); };
    const bool full = middlePreferred() <= middleMaximum() || (rateWidth > 0 && middleMinimum() <= middleMaximum());
    if (!full) {
        right[0].width = right[1].width = look::workspaceCompactSegmentWidth;
        if (middleMinimum() > middleMaximum()) {
            leftGap = look::gap;
            for (auto group : {std::span<Slot>(left), std::span<Slot>(middle)})
                for (auto &slot : group)
                    slot.after = std::min(slot.after, 2);
        }
        for (auto tier = static_cast<int>(Overflow::Placeholders); tier <= static_cast<int>(Overflow::Transport) &&
             middleMinimum() > middleMaximum(); ++tier)
            for (auto group : {std::span<Slot>(left), std::span<Slot>(middle), std::span<Slot>(right)})
                for (auto &slot : group)
                    if (static_cast<int>(slot.overflow) == tier)
                        slot.width = 0;
    }
    const int y = (getHeight() - look::fieldHeight) / 2, h = look::fieldHeight;
    const auto place = [&](std::span<const Slot> group, int x) {
        for (const auto &slot : group) {
            const bool shown = slot.width > 0;
            slot.item.setBounds(shown ? juce::Rectangle<int>(x, y, slot.width, h) : juce::Rectangle<int>());
            slot.item.setVisible(shown);
            if (shown)
                x += slot.width + slot.after;
        }
    };
    arrangementPage.setText(full ? "Arrangement" : "Arr");
    mix.setText(full ? "Mix View" : "Mix");
    place(left, leftMargin);
    place(middle, std::min(middlePreferred(), middleMaximum()));
    place(right, width - rightRoom_ - rightMargin - widthOf(right));
    if (const auto *item = editing(); item != nullptr) {
        if (item->isVisible())
            fieldEditor.setBounds(item->getBounds());
        else
            fieldEditor.setVisible(false);
    }
}
void TransportBar::setCornerRoom(int left, int right) {
    if (left == leftRoom_ && right == rightRoom_)
        return;
    leftRoom_ = left;
    rightRoom_ = right;
    resized();
}
juce::PopupMenu TransportBar::metronomeMenu() const {
    juce::PopupMenu menu;
    const auto current = root_.current();
    const auto safe = juce::Component::SafePointer<AdiRootComponent>(&root_);
    const auto options = current ? current->transport.metronomeOptions : MetronomeOptions{};
    const bool enabled = static_cast<bool>(current);
    menu.addItem("Enable Only While Recording", enabled, enabled && options.recordingOnly, [safe] {
        if (safe)
            safe->toggleMetronomeWhileRecording();
    });
    juce::PopupMenu sounds;
    constexpr std::array soundChoices{std::pair{MetronomeSound::Classic, "Classic"},
                                      std::pair{MetronomeSound::Click, "Click"},
                                      std::pair{MetronomeSound::Wood, "Wood"}};
    for (const auto &[sound, label] : soundChoices)
        sounds.addItem(label, enabled, enabled && options.sound == sound, [safe, value = sound] {
            if (safe)
                safe->setMetronomeSound(value);
        });
    menu.addSubMenu("Sound", sounds, enabled);
    const auto barTicks = enabled ? meterAt(root_.timelineTick(), current->meters).barTicks() : 0;
    const auto effective = metronomeRhythmFits(options.rhythm, barTicks) ? options.rhythm : MetronomeRhythm::Auto;
    juce::PopupMenu rhythms;
    for (std::size_t i = 0; i < metronomeDivisions.size(); ++i) {
        const auto rhythm = static_cast<MetronomeRhythm>(i);
        rhythms.addItem(metronomeDivisions[i].name, enabled && metronomeRhythmFits(rhythm, barTicks),
                        enabled && rhythm == effective, [safe, rhythm] {
            if (safe) safe->setMetronomeRhythm(rhythm);
        });
    }
    menu.addSubMenu("Rhythm", rhythms, enabled);
    menu.addSeparator();
    menu.addSectionHeader("Count-In");
    constexpr std::array choices{std::pair{0, "None"}, std::pair{1, "1 Bar"},
                                 std::pair{2, "2 Bars"}, std::pair{4, "4 Bars"}};
    for (const auto &[bars, label] : choices) {
        menu.addItem(label, static_cast<bool>(current), current && current->transport.countInBars == bars,
                     [safe, value = bars] {
                         if (safe)
                             safe->setCountIn(value);
                     });
    }
    if (current) {
        menu.addSeparator();
        menu.addCustomItem(100, std::make_unique<MetronomeVolumeRow>(root_, VolumeTarget::Metronome, options.levelDb),
                           nullptr, "Metronome");
        menu.addCustomItem(101, std::make_unique<MetronomeVolumeRow>(root_, VolumeTarget::Cue, current->cue.volumeDb),
                           nullptr, "Cue Volume");
    }
    return menu;
}
void TransportBar::refreshScale() {
    const auto *snapshot = root_.reader().get();
    const bool available = snapshot && snapshot->scaleMode.has_value();
    if (scaleAvailable_ != available) {
        scaleAvailable_ = available;
        resized();
    }
    if (!available)
        return;
    const auto &song = *snapshot->scaleMode;
    bool enabled = song.enabled;
    int tonic = song.root;
    const auto *scale = findScale(song.scale);
    if (const auto *clip = root_.clipView.details(); clip && clip->kind == "midi" &&
        clip->id == root_.arrangement.geometry.selection.clip) {
        const auto &choice = clipScaleChoice(*clip);
        tonic = static_cast<int>(choice.root);
        scale = findScale(choice.id);
        enabled = clip->scale.local;
    }
    const int nextRoot = std::clamp(tonic, 0, 11);
    const int nextScale = scale ? static_cast<int>(scale - kScales.data()) : 0;
    scaleMode.setToggleState(enabled, juce::dontSendNotification);
    // Avoid constructing two temporary JUCE strings on every frame.
    if (nextRoot != shownRoot_) {
        shownRoot_ = nextRoot;
        scaleRoot.setText(kScaleRoots[static_cast<std::size_t>(shownRoot_)]);
    }
    if (nextScale != shownScale_) {
        shownScale_ = nextScale;
        scaleName.setText(kScales[static_cast<std::size_t>(shownScale_)].name);
    }
    for (auto *item : {&scaleRoot, &scaleName}) {
        item->setEnabled(enabled);
        item->setAlpha(enabled ? 1.f : .45f);
    }
}

juce::PopupMenu TransportBar::scaleMenu(bool roots) {
    juce::PopupMenu menu;
    const int count = static_cast<int>(roots ? kScaleRoots.size() : kScales.size());
    for (int i = 0; i < count; ++i) {
        const auto index = static_cast<std::size_t>(i);
        menu.addItem(roots ? kScaleRoots[index] : kScales[index].name, scaleMode.getToggleState(),
                     i == (roots ? shownRoot_ : shownScale_), [safe = SafePointer<TransportBar>(this), roots, i] {
            if (safe && safe->scaleMode.getToggleState())
                safe->changeScale(true, roots ? i : safe->shownRoot_, roots ? safe->shownScale_ : i);
        });
    }
    return menu;
}

bool TransportBar::changeScale(bool enabled, int rootKey, int scaleIndex) {
    if (!scaleAvailable_ || rootKey < 0 || rootKey >= 12 ||
        scaleIndex < 0 || scaleIndex >= static_cast<int>(kScales.size()))
        return false;
    const auto &scale = kScales[static_cast<std::size_t>(scaleIndex)];
    constexpr auto label = "Change Scale Mode";
    std::vector<OpRequest> ops;
    const auto &song = *root_.reader().get()->scaleMode;
    if (song.enabled != enabled || song.root != rootKey || song.scale != scale.id)
        ops.push_back(track_edits_detail::op("project.setScaleMode",
            {{"enabled", enabled}, {"root", rootKey}, {"scale", scale.id}}, label));
    for (auto id : root_.arrangement.geometry.selectedClips()) {
        const auto read = engine::readClipDetails(root_.editStore(), id, false);
        if (!read.clip)
            return false;
        if (read.clip->kind != "midi")
            continue;
        auto edit = enabled ? setClipScale(*read.clip, rootKey, scale.id, scale.mask)
                            : setClipScaleMode(*read.clip, false);
        for (auto &op : edit.ops) {
            op.label = label;
            ops.push_back(std::move(op));
        }
    }
    return root_.submitEdits(std::move(ops));
}

void TransportBar::refreshFollow() {
    follow.setToggleState(root_.state().follow, juce::dontSendNotification);
    const bool paused = root_.state().follow && root_.playing() && root_.arrangement.followPaused;
    if (follow.pausedFollow != paused) {
        follow.pausedFollow = paused;
        follow.repaint();
    }
}
void TransportBar::refresh() {
    if (const double bpm = root_.bpm(); bpm != shownBpm_) {
        shownBpm_ = bpm;
        tempo.setText(juce::String(bpm, 2));
    }
    // Bars, beats and sixteenths, as Live shows the position, and the signature in force there,
    // in the project's meters (#299).
    const auto &meters = root_.reader().meters();
    const auto tick = root_.timelineTick();
    if (const auto at = barPosition(tick, meters); at != shownPosition_) {
        shownPosition_ = at;
        position.setText(juce::String(at.bar) + ".  " + juce::String(at.beat) + ".  " + juce::String(at.sixteenth));
    }
    const auto &meter = meterAt(tick, meters);
    if (const auto shown = static_cast<std::uint32_t>(meter.numerator) << 16 | meter.denominator;
        shown != shownSignature_) {
        shownSignature_ = shown;
        signature.setText(juce::String(meter.numerator) + " / " + juce::String(meter.denominator));
    }
    // The automation LED while the arrangement holds a change of signature (manual 6.5).
    if (const bool changes = meters.size() > 1; changes != signature.automationLed) {
        signature.automationLed = changes;
        signature.repaint();
    }
    // The loop's fields (manual 6.6): its start, a position, and its length in bars, beats and
    // sixteenths of the meter at its start; the switches from the transport's saved state.
    const auto &transport = root_.reader().transport();
    if (const auto start = barPosition(transport.loopStartTicks, meters); start != shownLoopStart_) {
        shownLoopStart_ = start;
        loopStart.setText(juce::String(start.bar) + ".  " + juce::String(start.beat) + ".  " + juce::String(start.sixteenth));
    }
    if (const auto length = barSpan(transport.loopStartTicks, transport.loopEndTicks - transport.loopStartTicks, meters);
        length != shownLoopLength_) {
        shownLoopLength_ = length;
        loopLength.setText(juce::String(length.bar) + ".  " + juce::String(length.beat) + ".  " + juce::String(length.sixteenth));
    }
    metronome.setToggleState(transport.metronome, juce::dontSendNotification);
    punchIn.setToggleState(transport.punchIn, juce::dontSendNotification);
    loop.setToggleState(transport.loopEnabled, juce::dontSendNotification);
    punchOut.setToggleState(transport.punchOut, juce::dontSendNotification);
    play.setToggleState(root_.playing(), juce::dontSendNotification);
    const int nudge = root_.phaseNudge ? root_.phaseNudge() : 0;
    nudgeDown.setToggleState(nudge < 0, juce::dontSendNotification);
    nudgeUp.setToggleState(nudge > 0, juce::dontSendNotification);
    record.setToggleState(root_.arrangementRecordEnabled(), juce::dontSendNotification);
    overdub.setToggleState(root_.midiOverdub(), juce::dontSendNotification);
    keyboard.setToggleState(root_.computerMidiEnabled(), juce::dontSendNotification);
    midi.setToggleState(root_.midiMapMode(), juce::dontSendNotification);
    const bool canArmAutomation = root_.automationArmed && root_.armAutomation;
    automationArm.setEnabled(canArmAutomation);
    automationArm.setAlpha(canArmAutomation ? 1.f : .45f);
    automationArm.setToggleState(canArmAutomation && root_.automationArmed(), juce::dontSendNotification);
    indicators.setToggleState(root_.midiIn(), juce::dontSendNotification);
    midiOutIndicator.setToggleState(root_.midiOut(), juce::dontSendNotification);
    // Re-Enable Automation lights from the frame's snapshot (manual 25.4).
    reEnable.setToggleState(root_.reader().automationOverridden(), juce::dontSendNotification);
}
void TransportBar::refreshCpuMeter() {
    const auto overloaded = cpuLoad_ && (cpuLoad_->missedDeadline || cpuLoad_->current > 1.f);
    setCpuOverload((showAverage_ || showCurrent_) && overloaded &&
                   root_.commandSettings().get("audio.warnOnCurrentCpuOverload") == true);
    const auto toPercent = [](double fraction) {
        if (!std::isfinite(fraction) || fraction < 0.)
            return -1;
        return static_cast<int>(std::min(std::round(100. * fraction),
                                         static_cast<double>((std::numeric_limits<int>::max)())));
    };
    const auto average = showAverage_ && cpuLoad_ ? toPercent(cpuLoad_->average) : -1;
    const auto current = showCurrent_ && cpuLoad_ ? toPercent(cpuLoad_->current) : -1;
    cpu.setCpuLevels(average, current);
    const auto percent = textCurrent_ ? current : average;
    if (percent != shownCpuPercent_) {
        shownCpuPercent_ = percent;
        cpu.setText(percent < 0 ? juce::String{} : juce::String(percent) + " %");
    }
}
namespace {
juce::String lateBlockText(AdiRootComponent &root, const engine::LateBlock &block) {
    switch (block.cause) {
    case engine::LateCause::Device: return "The audio device missed a buffer.";
    case engine::LateCause::Disk: return "The disk did not deliver audio in time for this buffer.";
    case engine::LateCause::Graph: return "Switching to the rebuilt audio graph made this buffer late.";
    case engine::LateCause::Processing: break;
    }
    const auto &peaks = block.peaks;
    if (!peaks.track.nanoseconds)
        return "Audio processing missed a buffer deadline.";
    const auto name = [&](std::int64_t id) {
        const auto track = shownName(root.arrangement.geometry, root.reader(), id);
        return track.empty() ? "Track " + juce::String(id) : juce::String::fromUTF8(track.c_str());
    };
    const auto track = name(peaks.track.track);
    if (peaks.device.nanoseconds && root.devices.publication)
        if (const auto devices = root.devices.publication())
            if (const auto *device = publishedDevice(*devices, peaks.device.device);
                device && device->track == peaks.device.track) {
                const auto effect = juce::String::fromUTF8(device->name.c_str());
                if (device->track == peaks.track.track)
                    return "In the late buffer, " + track + " took the most time and " + effect + " was its slowest device.";
                return "In the late buffer, " + track + " took the most time and the slowest device was " +
                       effect + " on " + name(device->track) + ".";
            }
    return track + " took the most time in the late buffer.";
}
} // namespace
void TransportBar::setCpuLoad(std::optional<CpuLoad> load, bool audioEngineOn) {
    audioEngineOn_ = audioEngineOn;
    // Update on the device timer. The edit cursor's fallback rate can differ from the actual grant.
    const double hz = root_.deviceSampleRate();
    // Live retains the last grant while the engine is off. Until the first
    // grant the field stays hidden. Keep at least one decimal in kHz.
    if (audioEngineOn && std::isfinite(hz) && hz > 0. && shownRate_ != hz) {
        const bool firstGrant = shownRate_ == 0.;
        shownRate_ = hz;
        auto text = juce::String(hz / 1000., 3).trimCharactersAtEnd("0");
        if (text.endsWithChar('.'))
            text += "0";
        sampleRate.setText(text + " kHz", juce::dontSendNotification);
        if (firstGrant)
            resized();
    }
    const auto now = root_.input.ms();
    const bool wasLit = diskUntil_ != 0;
    if (audioEngineOn && load && load->diskUnderrun)
        diskUntil_ = now + 150; // Same flash interval as the MIDI activity indicators.
    else if (!audioEngineOn || !load || load->deviceReset || now >= diskUntil_ || diskUntil_ - now > 150)
        diskUntil_ = 0;
    if (wasLit != (diskUntil_ != 0))
        repaint();
    // Resolve track and device names on a new miss or the first sample with history.
    const bool newLate = load && load->late && (load->missedDeadline || !cpuLoad_ || !cpuLoad_->late);
    cpuLoad_ = load;
    refreshCpuMeter();
    if (load && !load->deviceReset && !newLate)
        return;
    const auto description = load && load->late ? lateBlockText(root_, *load->late)
        : juce::String("CPU Meter. How much of the audio thread's time is used.");
    if (cpu.getTooltip() != description) {
        cpu.setTooltip(description);
        root_.refreshInfoFor(cpu);
    }
}
void TransportBar::setCpuOverload(bool on) {
    if (cpu.overloadLed != on) {
        cpu.overloadLed = on;
        cpu.repaint();
    }
}
juce::PopupMenu TransportBar::cpuMenu() {
    juce::PopupMenu menu;
    const juce::Component::SafePointer<TransportBar> safe(this);
    // SC-768: independent levels, one number. Show the newly enabled level or the one left on.
    menu.addItem("Average", true, showAverage_, [safe] {
        if (safe) {
            safe->showAverage_ = !safe->showAverage_;
            safe->textCurrent_ = !safe->showAverage_ && safe->showCurrent_;
            safe->refreshCpuMeter();
        }
    });
    menu.addItem("Current", true, showCurrent_, [safe] {
        if (safe) {
            safe->showCurrent_ = !safe->showCurrent_;
            safe->textCurrent_ = safe->showCurrent_;
            safe->refreshCpuMeter();
        }
    });
    menu.addItem("Off", true, !showAverage_ && !showCurrent_, [safe] {
        if (safe) {
            safe->showAverage_ = safe->showCurrent_ = safe->textCurrent_ = false;
            safe->refreshCpuMeter();
        }
    });
    menu.addSeparator();
    const bool warn = root_.commandSettings().get("audio.warnOnCurrentCpuOverload") == true;
    menu.addItem("Warn on Current CPU Overload", true, warn, [safe, warn] {
        if (safe && safe->root_.setCpuOverloadWarning(!warn)) safe->refreshCpuMeter();
    });
    menu.addItem("Audio Engine On", static_cast<bool>(root_.applicationCommand), audioEngineOn_, [safe] {
        if (safe) safe->root_.command(AppCommands::AudioEngine);
    });
    menu.addItem("Configure Audio", static_cast<bool>(root_.openAudioSettings), false, [safe] {
        if (safe && safe->root_.openAudioSettings) safe->root_.openAudioSettings();
    });
    return menu;
}
void TransportBar::paint(juce::Graphics &g) {
    g.fillAll(look::frame);
    if (cpu.isVisible()) {
        const juce::Rectangle<int> light(cpu.getRight() + 1, cpu.getY(), 28, cpu.getHeight());
        g.setColour(diskUntil_ != 0 ? juce::Colour(0xffff7e43) : look::field);
        g.fillRect(light);
        if (diskUntil_ != 0) {
            g.setColour(look::ink);
            g.setFont(look::font(look::fontBody));
            g.drawText("Disk", light, juce::Justification::centred);
        }
    }
    const auto group = arrangementPage.getBounds().getUnion(mix.getBounds()).toFloat();
    if (!group.isEmpty()) {
        g.setColour(look::field);
        g.fillRoundedRectangle(group.expanded(look::hairline), look::radiusGroup);
    }
}
void TransportBar::focus() {
    for (auto *item : std::array<juce::Component *, 4>{lastFocused_, &link, &tap, &play})
        if (item != nullptr && item->isVisible() && item->isEnabled()) {
            focusIfShowing(*item);
            return;
        }
}
juce::String TransportBar::adjustTime(TimeField field, int part, double steps, bool commit) {
    const auto current = root_.current();
    if (!current)
        return {};
    const auto &meters = current->meters;
    const auto range = loopOf(current->transport);
    if (field == TimeField::LoopLength) {
        const auto &meter = meterAt(range.start, meters);
        const auto sixteenth = textproj::kWhole / 16;
        const auto unit = part == 0 ? meter.barTicks() : part == 1 ? textproj::kWhole / meter.denominator : sixteenth;
        const auto length = std::max<std::int64_t>(std::min(range.length(), sixteenth),
            range.length() + std::llround(steps * static_cast<double>(unit)));
        if (commit && length != range.length())
            root_.setLoopRange({range.start, range.start + length});
        return formatPosition(barSpan(range.start, length, meters), ".  ");
    }
    const auto tick = field == TimeField::LoopStart ? range.start
                                                   : root_.playing() ? root_.timelineTick()
                                                                     : root_.arrangement.geometry.selection.insert;
    const int whole = static_cast<int>(steps);
    auto value = adjustedPosition(tick, meters, part, whole);
    if (const double fraction = steps - whole; fraction != 0.) {
        const auto next = adjustedPosition(value, meters, part, fraction < 0. ? -1 : 1);
        value += std::llround(std::abs(fraction) * static_cast<double>(next - value));
    }
    if (commit && value != tick) {
        if (field == TimeField::Position)
            root_.arrangement.placeInsertMarker(value);
        else
            root_.setLoopRange({value, value + range.length()});
    }
    return formatPosition(barPosition(value, meters), ".  ");
}
void TransportBar::beginFieldEdit(BarValue &item, const juce::String &text,
                                  std::function<bool(const std::string &)> commit) {
    editing_ = &item;
    commit_ = std::move(commit);
    fieldEditor.setTitle(item.getTitle());
    fieldEditor.setBounds(item.getBounds());
    fieldEditor.bind(item, text);
    fieldEditor.setVisible(true);
    fieldEditor.selectAll();
    if (fieldEditor.isShowing())
        focusIfShowing(fieldEditor);
}
void TransportBar::beginTempoEdit() {
    beginFieldEdit(tempo, juce::String(root_.bpm(), 2), [this](const std::string &t) { return root_.setTempoAtPlay(t); });
}
void TransportBar::beginPositionEdit() {
    const auto at = barPosition(root_.timelineTick(), root_.reader().meters());
    beginFieldEdit(position, formatPosition(at, "."),
                   [this](const std::string &t) { return root_.setPositionAt(t); });
}
void TransportBar::beginLoopStartEdit() {
    const auto at = barPosition(root_.reader().transport().loopStartTicks, root_.reader().meters());
    beginFieldEdit(loopStart, formatPosition(at, "."),
                   [this](const std::string &t) { return root_.setLoopStartAt(t); });
}
void TransportBar::beginLoopLengthEdit() {
    const auto &t = root_.reader().transport();
    const auto length = barSpan(t.loopStartTicks, t.loopEndTicks - t.loopStartTicks, root_.reader().meters());
    beginFieldEdit(loopLength, formatPosition(length, "."),
                   [this](const std::string &text) { return root_.setLoopLengthAt(text); });
}
void TransportBar::beginSignatureEdit() {
    const auto &meter = meterAt(root_.timelineTick(), root_.reader().meters());
    beginFieldEdit(signature, juce::String(meter.numerator) + "/" + juce::String(meter.denominator),
                   [this](const std::string &t) { return root_.setMeterAtPlay(t); });
}
void TransportBar::cancelDrags() {
    for (auto *field : {&tempo, &signature, &position, &loopStart, &loopLength})
        field->cancelValueDrag();
    grooveAmount.cancelValueDrag();
}
} // namespace adi::ui
