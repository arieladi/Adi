// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_controls.hpp"
#include "adi/settings/store.hpp"
#include "ui_value_entry.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <new>
namespace adi::ui {
double roundSliderStep(double snapped, double interval) noexcept {
    if (interval <= 0.)
        return snapped;
    // Match JUCE's seven decimal places. A step such as .25 needs two, not one.
    for (double scale = 1.; scale <= 1.e7; scale *= 10.)
        if (std::round(interval * scale) / scale == interval)
            return std::round(snapped * scale) / scale;
    return snapped;
}

void setSliderRange(juce::Slider &slider, double minimum, double maximum, double interval,
                    juce::NormalisableRange<double>::ValueRemapFunction fromPosition,
                    juce::NormalisableRange<double>::ValueRemapFunction toPosition) {
    if (!fromPosition && !toPosition && std::trunc(interval) == interval) {
        slider.setRange(minimum, maximum, interval);
        return;
    }
    // JUCE snaps before notifying listeners. Its multiply-add can be fused on one platform
    // and separate on another. Keep its choice of step, then remove that last-bit difference.
    const auto snap = [interval](double low, double high, double value) {
        const double snapped = juce::NormalisableRange<double>(low, high, interval).snapToLegalValue(value);
        if (snapped == low || snapped == high)
            return snapped;
        return roundSliderStep(snapped, interval);
    };
    juce::NormalisableRange<double> range(minimum, maximum, std::move(fromPosition), std::move(toPosition), snap);
    range.interval = interval;
    slider.setNormalisableRange(range);
}

// JUCE's drag token refers to the slider. A callback may rebuild its owner;
// there is no End notification to dispatch once its slider has been destroyed.
class ValueSlider::DragNotification {
  public:
    explicit DragNotification(ValueSlider &slider) : slider_(&slider) {
        token_ = ::new (storage_) ScopedDragNotification(slider);
    }
    ~DragNotification() {
        if (slider_)
            std::destroy_at(token_);
    }
    void abandon() noexcept { slider_ = nullptr; }

  private:
    juce::Component::SafePointer<ValueSlider> slider_;
    alignas(ScopedDragNotification) std::byte storage_[sizeof(ScopedDragNotification)];
    ScopedDragNotification *token_ = nullptr;
};

ValueSlider::ValueSlider() {
    setVelocityBasedMode(false);
    setVelocityModeParameters(1., 1, 0., false);
    setMouseClickGrabsKeyboardFocus(false);
}
ValueSlider::~ValueSlider() {
    if (drag_)
        drag_->abandon();
    if (unboundedMouse_)
        unboundedMouse_->enableUnboundedMouseMovement(false);
}
void ValueSlider::enableValueEdits(std::optional<double> defaultValue, double step) {
    default_ = defaultValue;
    step_ = step;
    editsEnabled_ = true;
    setWantsKeyboardFocus(true);
    configureValueLabel();
}
juce::Label *ValueSlider::valueLabel() const noexcept {
    for (auto *child : getChildren())
        if (auto *label = dynamic_cast<juce::Label *>(child))
            return label;
    return nullptr;
}
void ValueSlider::configureValueLabel() {
    setTextBoxIsEditable(false);
    if (auto *label = valueLabel())
        label->setInterceptsMouseClicks(false, false);
}
void ValueSlider::lookAndFeelChanged() {
    juce::Slider::lookAndFeelChanged();
    if (editsEnabled_)
        configureValueLabel();
}
void ValueSlider::giveValueFocus() {
    if (auto focus = onValueFocus)
        focus();
    else if (editsEnabled_)
        focusIfShowing(*this);
}
const settings::AppSettings *ValueSlider::inputSettings() const {
    return settingsSource_ ? &settingsSource_() : settings_;
}
bool ValueSlider::isResetClick(const juce::ModifierKeys &mods) const {
    // Every modifier preset (Live, Cubase, Bitwig, and any later one) shares the explicit ADI
    // value-control chords: a click asks nothing of the preset. Never rewrite their command key to the
    // Mac's physical Control key.
    return !mods.isPopupMenu() && mods.withoutMouseButtons().getRawFlags() == juce::ModifierKeys::commandModifier;
}
bool ValueSlider::opensOnClick() const {
    const auto *settings = inputSettings();
    return entryOnClick_ || labelEntry_ ||
           (!isRotary() && onValueEntry && settings && settings->get("lookfeel.valueBoxMode") == "text");
}
bool ValueSlider::discreteEdit(bool reset, const std::function<bool()> &change) {
    if (!isEnabled() || discrete_ || drag_)
        return false;
    const SafePointer<ValueSlider> alive(this);
    discrete_ = true;
    resetting_ = reset;
    bool applied = false;
    {
        DragNotification notification(*this);
        if (alive)
            applied = change();
    }
    if (alive) {
        resetting_ = false;
        discrete_ = false;
    }
    return applied;
}
bool ValueSlider::resetValue() {
    if (!isEnabled() || (!default_ && !onValueReset))
        return false;
    const SafePointer<ValueSlider> alive(this);
    if (auto permit = allowValueReset; permit && !permit())
        return false;
    if (!alive)
        return false;
    cancelClickAction();
    fineKeyValue_.reset();
    const auto fallback = default_;
    auto reset = onValueReset;
    if (!reset && getValue() == *fallback)
        return true;
    return discreteEdit(true, [this, fallback, reset = std::move(reset)] {
        if (reset)
            return reset();
        setValue(*fallback, juce::sendNotificationSync);
        return true;
    });
}
bool ValueSlider::setValueAsEdit(double value) {
    fineKeyValue_.reset();
    if (!isEnabled() || !std::isfinite(value))
        return false;
    const double next = getNormalisableRange().snapToLegalValue(snapValue(value, notDragging));
    if (getValue() == next)
        return true;
    if (discrete_) {
        setValue(next, juce::sendNotificationSync);
        return true;
    }
    return discreteEdit(false, [this, next] {
        setValue(next, juce::sendNotificationSync);
        return true;
    });
}
void ValueSlider::openValueEntry(juce::juce_wchar first) {
    if (!isEnabled())
        return;
    if (auto open = onValueEntry) {
        open(first);
        return;
    }
    if (!valueEntry_)
        valueEntry_ = std::make_unique<ValueEntry>(getTitle(), [this](const juce::String &text) {
            if (valueFromTextFunction)
                setValueAsEdit(getValueFromText(text));
            else if (const auto number = valueNumber(text))
                setValueAsEdit(*number);
        }, false);
    const auto *label = valueLabel();
    const auto area = label && !label->getBounds().isEmpty() ? label->getBounds() : getLocalBounds();
    const auto bounds = valueEntryBounds ? valueEntryBounds() : area.withHeight(std::min(area.getHeight(), 20)).withCentre(area.getCentre());
    if (valueEntry_->getParentComponent() == this)
        valueEntry_->toFront(false);
    valueEntry_->open(*this, bounds, getTextFromValue(getValue()), first);
}
bool ValueSlider::keyPressed(const juce::KeyPress &key) {
    if (!isEnabled())
        return false;
    const SafePointer<ValueSlider> alive(this);
    if (auto before = beforeValueKey; before && before(key))
        return true;
    if (!alive)
        return true;
    const auto mods = key.getModifiers();
    const auto code = key.getKeyCode();
    if (dragEscape_ && code == juce::KeyPress::escapeKey && cancelValueDrag())
        return true;
    const bool onlyShift = !mods.isAltDown() && !mods.isCtrlDown() && !mods.isCommandDown();
    if (editsEnabled_ && !pressed_ && onlyShift && (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey)) {
        cancelClickAction();
        const double step = step_ > 0. ? step_ : getInterval() > 0. ? getInterval() : (getMaximum() - getMinimum()) / 100.;
        const double delta = (code == juce::KeyPress::upKey ? step : -step) * fineScale(mods);
        if (auto apply = onValueStep) {
            fineKeyValue_.reset();
            return discreteEdit(false, [apply = std::move(apply), delta] { return apply(delta); });
        }
        const double current = getValue();
        if (!mods.isShiftDown())
            return setValueAsEdit(current + delta);
        // Preserve sub-interval motion between fine keypresses; a published value
        // from elsewhere starts a new series at the actual displayed setting.
        const auto from = fineKeyValue_ && fineKeyValue_->displayed == current ? fineKeyValue_->target : current;
        const auto target = std::clamp(from + delta, getMinimum(), getMaximum());
        const bool applied = setValueAsEdit(target);
        if (alive && applied) {
            const auto expected = getNormalisableRange().snapToLegalValue(snapValue(target, notDragging));
            if (expected == getValue())
                fineKeyValue_ = FineKeyValue{target, expected};
        }
        return applied;
    }
    fineKeyValue_.reset();
    if (!editsEnabled_)
        return juce::Slider::keyPressed(key);
    if (!mods.isAnyModifierKeyDown() && (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey))
        return resetValue();
    // Allow Shift-produced numeric starters ('+' on US QWERTY, '0'-'9' and '.' on AZERTY/Czech/Slovak).
    const auto first = onlyShift ? valueEntryStart(key) : static_cast<juce::juce_wchar>(0);
    if ((!mods.isAnyModifierKeyDown() && code == juce::KeyPress::returnKey) || first != 0) {
        cancelClickAction();
        openValueEntry(first);
        return true;
    }
    return juce::Slider::keyPressed(key);
}
void ValueSlider::cancelClickAction() noexcept {
    stopTimer();
    clickEntry_ = false;
    clickValue_.reset();
    rampTo_.reset();
}
void ValueSlider::mouseDown(const juce::MouseEvent &event) {
    if (!isEnabled() || pressed_)
        return;
    fineKeyValue_.reset();
    cancelClickAction();
    if (event.mods.isPopupMenu() || event.mods.isMiddleButtonDown())
        return;
    if (isResetClick(event.mods) && (default_ || onValueReset)) {
        const SafePointer<ValueSlider> alive(this);
        resetValue();
        if (alive)
            giveValueFocus();
        return;
    }
    if (event.getNumberOfClicks() >= 2 && (default_ || onValueReset))
        return;

    pressed_ = true;
    dragStartValue_ = getValue();
    moved_ = false;
    touchAccepted_ = true;
    positionalDrag_ = false;
    const auto *label = valueLabel();
    const auto style = getSliderStyle();
    labelEntry_ = editsEnabled_ && style != LinearBar && style != LinearBarVertical &&
                 label && label->getBounds().contains(event.getPosition());
    jumpTo_.reset();
    const auto origin = localPointToGlobal(juce::Point<int>{}).toFloat();
    lastScreen_ = event.position + origin;
    downLocal_ = event.position;
    downScreen_ = lastScreen_;
    downCentreScreen_ = getLocalBounds().toFloat().getCentre() + origin;
    proportion_ = valueToProportionOfLength(getValue());
    const auto *settings = inputSettings();
    penTablet_ = settings && settings->get("lookfeel.penTabletMode") == true;
    if (isRotary()) {
        const auto mode = settings && !entryOnClick_ ? settings->get("lookfeel.knobMode") : settings::Value{};
        switch (getSliderStyle()) {
        case RotaryVerticalDrag: axis_ = DragAxis::Vertical; break;
        case RotaryHorizontalDrag: axis_ = DragAxis::Horizontal; break;
        case Rotary: axis_ = DragAxis::Rotary; break;
        default: axis_ = DragAxis::Both; break;
        }
        if (mode == "vertical") axis_ = DragAxis::Vertical;
        if (mode == "horizontal") axis_ = DragAxis::Horizontal;
        if (mode == "rotary") axis_ = DragAxis::Rotary;
        return;
    }
    axis_ = isVertical() ? DragAxis::Vertical : DragAxis::Horizontal;
    if ((!isVertical() && !isHorizontal()) || opensOnClick())
        return;
    auto mode = getSliderSnapsToMousePosition() ? SliderMode::Jump : SliderMode::Relative;
    if (settings && settings->stored().contains("lookfeel.sliderMode")) {
        const auto setting = settings->get("lookfeel.sliderMode");
        if (setting == "jump") mode = SliderMode::Jump;
        if (setting == "touch") mode = SliderMode::Touch;
        if (setting == "ramp") mode = SliderMode::Ramp;
        if (setting == "relative") mode = SliderMode::Relative;
    }
    positionalDrag_ = mode == SliderMode::Touch || mode == SliderMode::Jump;
    if (mode == SliderMode::Touch) {
        const auto at = axis_ == DragAxis::Vertical ? event.position.y : event.position.x;
        touchAccepted_ = std::abs(at - getPositionOfValue(getValue())) <= 8.f;
    } else if (mode == SliderMode::Jump && !event.mods.isShiftDown()) {
        jumpTo_ = proportionAt(event.position);
    } else if (mode == SliderMode::Ramp) {
        rampTo_ = proportionAt(event.position);
        rampFine_ = fineScale(event.mods);
        startTimer(default_ || onValueReset ? juce::MouseEvent::getDoubleClickTimeout() : 16);
    }
}
double ValueSlider::proportionAt(juce::Point<float> point) const {
    const auto start = getPositionOfValue(getMinimum()), end = getPositionOfValue(getMaximum());
    const auto at = axis_ == DragAxis::Vertical ? point.y : point.x;
    return end == start ? proportion_ : std::clamp(static_cast<double>((at - start) / (end - start)), 0., 1.);
}
double ValueSlider::mouseDelta(juce::Point<float> point, juce::Point<float> screen) const {
    if (positionalDrag_)
        return proportionAt(point) - proportionAt(downLocal_ + (lastScreen_ - downScreen_));
    if (axis_ == DragAxis::Rotary) {
        const auto from = lastScreen_ - downCentreScreen_, to = screen - downCentreScreen_;
        if (from.getDistanceSquaredFromOrigin() < 1.f || to.getDistanceSquaredFromOrigin() < 1.f)
            return 0.;
        const auto angle = std::atan2(static_cast<double>(to.x), -static_cast<double>(to.y)) -
                           std::atan2(static_cast<double>(from.x), -static_cast<double>(from.y));
        const auto parameters = getRotaryParameters();
        const auto sweep = parameters.endAngleRadians - parameters.startAngleRadians;
        return sweep > 0.f ? std::remainder(angle, juce::MathConstants<double>::twoPi) / sweep : 0.;
    }
    const auto offset = screen - lastScreen_;
    const auto pixels = axis_ == DragAxis::Vertical ? -offset.y :
                        axis_ == DragAxis::Horizontal ? offset.x : offset.x - offset.y;
    return static_cast<double>(pixels) / std::max(1, getMouseDragSensitivity());
}
void ValueSlider::startValueDrag() {
    if (drag_)
        return;
    const SafePointer<ValueSlider> alive(this);
    auto boundary = std::make_unique<DragNotification>(*this);
    if (alive) {
        drag_ = std::move(boundary);
        if (dragEscape_)
            giveValueFocus();
    }
}
bool ValueSlider::cancelValueDrag() {
    if (!std::exchange(pressed_, false))
        return false;
    moved_ = false;
    cancelClickAction();
    jumpTo_.reset();
    if (unboundedMouse_) {
        unboundedMouse_->enableUnboundedMouseMovement(false);
        unboundedMouse_.reset();
    }
    if (drag_) {
        const SafePointer<ValueSlider> alive(this);
        cancellingDrag_ = true;
        setValue(dragStartValue_, juce::dontSendNotification);
        // Balance JUCE's drag notification even when the edit is cancelled.
        if (alive)
            drag_.reset();
        if (alive)
            cancellingDrag_ = false;
    }
    return true;
}
void ValueSlider::commitOnRelease(std::function<void()> commit) {
    enableDragEscape();
    setWantsKeyboardFocus(true);
    onValueFocus = [this] { focusIfShowing(*this); };
    // Pointer moves only change the display. Text and programmatic edits
    // still arrive as one value change without a pointer boundary.
    onValueChange = [this, commit] {
        if (!isValueDragging() && !isDiscreteEdit()) commit();
    };
    onDragEnd = [this, commit] {
        if (!isCancellingDrag() && (isDiscreteEdit() || getValue() != dragStartValue_)) commit();
    };
}
void ValueSlider::applyDragProportion(double next) {
    proportion_ = std::clamp(next, 0., 1.);
    const auto value = snapValue(proportionOfLengthToValue(proportion_), absoluteDrag);
    const SafePointer<ValueSlider> alive(this);
    startValueDrag();
    if (alive)
        setValue(value, juce::sendNotificationSync);
}
void ValueSlider::mouseDrag(const juce::MouseEvent &event) {
    const auto screen = event.position + localPointToGlobal(juce::Point<int>{}).toFloat();
    if (!pressed_ || !isEnabled() || !touchAccepted_ || screen == lastScreen_)
        return;
    // A press becomes a drag once the pointer has really moved (the shared threshold): a slip of a
    // pixel on the first click of a double-click stays a click, so the double-click is one reset.
    if (!moved_ && screen.getDistanceFrom(downScreen_) < kDragSlop)
        return;
    moved_ = true;
    const double fine = fineScale(event.mods);
    const auto stableLocal = downLocal_ + (screen - downScreen_);
    if (rampTo_) {
        rampTo_ = proportionAt(stableLocal);
        rampFine_ = fine;
        lastScreen_ = screen;
        return;
    }
    const auto delta = mouseDelta(stableLocal, screen) * fine;
    lastScreen_ = screen;
    // Accumulate movement before JUCE quantizes the displayed value.
    const double base = jumpTo_ && fine == 1. ? *jumpTo_ : proportion_;
    jumpTo_.reset();
    // Software peers deliver drag events without a native cursor to reposition.
    const auto *peer = getPeer();
    if (peer && peer->getNativeHandle() && !unboundedMouse_ && !positionalDrag_ && axis_ != DragAxis::Rotary &&
        event.source.isDragging() &&
        allowsUnboundedMouseDrag(penTablet_, event.source.isPen(), event.source.canDoUnboundedMovement())) {
        unboundedMouse_ = event.source;
        unboundedMouse_->enableUnboundedMouseMovement(true, true);
    }
    if (delta != 0. || base != proportion_)
        applyDragProportion(base + delta);
}
void ValueSlider::mouseUp(const juce::MouseEvent &event) {
    const SafePointer<ValueSlider> alive(this);
    // JUCE can send the last movement only on release, even before the first drag event.
    // Keep the same drag boundary and let mouseDrag enforce the click threshold.
    const auto releaseScreen = event.position + localPointToGlobal(juce::Point<int>{}).toFloat();
    if (event.mouseWasDraggedSinceMouseDown() || releaseScreen.getDistanceFrom(downScreen_) >= kDragSlop)
        ValueSlider::mouseDrag(event);
    if (!alive || !std::exchange(pressed_, false))
        return;
    if (unboundedMouse_) {
        unboundedMouse_->enableUnboundedMouseMovement(false);
        unboundedMouse_.reset();
    }
    const auto click = std::exchange(jumpTo_, {});
    const bool clicked = !moved_ && !drag_;
    rampTo_.reset();
    stopTimer();
    auto boundary = std::move(drag_);
    boundary.reset();
    if (!alive)
        return;
    if (clicked && opensOnClick()) {
        clickEntry_ = true;
        startTimer(juce::MouseEvent::getDoubleClickTimeout());
    } else if (clicked && click) {
        const auto value = proportionOfLengthToValue(*click);
        if (default_ || onValueReset) {
            clickValue_ = value;
            startTimer(juce::MouseEvent::getDoubleClickTimeout());
        } else {
            setValueAsEdit(value);
        }
    }
    if (alive)
        giveValueFocus();
}
void ValueSlider::mouseDoubleClick(const juce::MouseEvent &event) {
    if (event.mods.isPopupMenu() || isResetClick(event.mods) || !isEnabled())
        return;
    const SafePointer<ValueSlider> alive(this);
    cancelClickAction();
    if (!resetValue() && alive && !default_ && !onValueReset)
        juce::Slider::mouseDoubleClick(event);
    if (alive)
        giveValueFocus();
}
void ValueSlider::timerCallback() {
    if (rampTo_) {
        const auto next = proportion_ + std::clamp(*rampTo_ - proportion_, -.04 * rampFine_, .04 * rampFine_);
        if (getTimerInterval() != 16)
            startTimer(16);
        if (next != proportion_ && isEnabled())
            applyDragProportion(next);
        return;
    }
    stopTimer();
    if (std::exchange(clickEntry_, false)) {
        if (!isShowing() || hasKeyboardFocus(true) || focuslessClickEntry_)
            openValueEntry(0);
    } else if (const auto value = std::exchange(clickValue_, {})) {
        setValueAsEdit(*value);
    }
}
} // namespace adi::ui

namespace adi::ui::controls {
namespace {
// The sheet's arc: degrees from twelve o'clock, clockwise, as JUCE's radians.
float radians(float degrees) noexcept { return degrees * juce::MathConstants<float>::pi / 180.f; }
juce::Point<float> polar(juce::Point<float> c, float r, float degrees) noexcept {
    const float a = radians(degrees);
    return {c.x + r * std::sin(a), c.y - r * std::cos(a)};
}
void stroke(juce::Graphics &g, juce::Point<float> c, float r, float from, float to, float width) {
    if (std::abs(to - from) < 0.01f)
        return;
    juce::Path arc;
    arc.addCentredArc(c.x, c.y, r, r, 0.f, radians(std::min(from, to)), radians(std::max(from, to)), true);
    g.strokePath(arc, juce::PathStrokeType(width, juce::PathStrokeType::curved, juce::PathStrokeType::butt));
}
void label(juce::Graphics &g, juce::Rectangle<float> r, const juce::String &text, juce::Colour colour, float size,
           bool strong, juce::Justification where = juce::Justification::centred, bool cut = false) {
    if (text.isEmpty())
        return;
    g.setColour(colour);
    g.setFont(look::font(size, strong));
    if (cut) {
        // Cut at the box's edge, as Live cuts "All Channe" (Live 12 manual, Figure 6.1): no ellipsis.
        juce::Graphics::ScopedSaveState keep(g);
        g.reduceClipRegion(r.toNearestInt());
        g.drawText(text, r, where, false);
        return;
    }
    g.drawFittedText(text, r.toNearestInt(), where, 1, 1.f);
}
constexpr float kKnobStart = -135.f, kKnobEnd = 135.f;
} // namespace
ButtonState stateOf(bool on, bool over, bool down, bool enabled, Lit lit) noexcept {
    if (!enabled)
        return on ? ButtonState::DisabledOn : ButtonState::Disabled;
    if (on)
        return lit == Lit::Record ? ButtonState::OnRecord : lit == Lit::Value ? ButtonState::OnValue : ButtonState::On;
    if (down)
        return ButtonState::Pressed;
    return over ? ButtonState::Over : ButtonState::Rest;
}
juce::Colour labelColour(ButtonState state) noexcept {
    switch (state) {
    case ButtonState::On:
    case ButtonState::OnRecord:
    case ButtonState::OnValue:
        return look::ink;
    case ButtonState::Disabled:
        return look::textFaint;
    case ButtonState::DisabledOn:
        return look::ink.withMultipliedAlpha(0.6f);
    case ButtonState::Rest:
    case ButtonState::Over:
    case ButtonState::Pressed:
        break;
    }
    return look::text;
}
void button(juce::Graphics &g, juce::Rectangle<float> r, ButtonState state, const juce::String &text, float fontSize) {
    juce::Colour fill = look::buttonRest, edge = look::buttonEdge;
    bool edged = true;
    switch (state) {
    case ButtonState::Over:
        fill = look::buttonHover;
        edge = look::buttonHoverEdge;
        break;
    case ButtonState::Pressed:
        fill = look::buttonPressed;
        edge = look::buttonPressedEdge;
        break;
    case ButtonState::On:
        fill = look::accent;
        edged = false;
        break;
    case ButtonState::OnRecord:
        fill = look::record;
        edged = false;
        break;
    case ButtonState::OnValue:
        fill = look::value;
        edged = false;
        break;
    case ButtonState::Disabled:
        fill = look::buttonDisabled;
        edge = look::buttonDisabledEdge;
        break;
    case ButtonState::DisabledOn:
        fill = look::accent.withMultipliedAlpha(0.45f);
        edged = false;
        break;
    case ButtonState::Rest:
        break;
    }
    const float radius = std::min(look::radiusControl, r.getHeight() / 2);
    g.setColour(fill);
    g.fillRoundedRectangle(r, radius);
    if (edged) {
        g.setColour(edge);
        g.drawRoundedRectangle(r.reduced(look::hairline / 2), radius, look::hairline);
    }
    label(g, r.reduced(2.f, 0.f), text, labelColour(state), fontSize, true);
}
void roundButton(juce::Graphics &g, juce::Rectangle<float> r, ButtonState state) {
    // The button's fill and edge for the state, on a circle (part B's states, round).
    juce::Colour fill = look::buttonRest, edge = look::buttonEdge;
    switch (state) {
    case ButtonState::Over:
        fill = look::buttonHover;
        edge = look::buttonHoverEdge;
        break;
    case ButtonState::Pressed:
        fill = look::buttonPressed;
        edge = look::buttonPressedEdge;
        break;
    case ButtonState::On:
        fill = edge = look::accent;
        break;
    case ButtonState::OnRecord:
        fill = edge = look::record;
        break;
    case ButtonState::OnValue:
        fill = edge = look::value;
        break;
    case ButtonState::Disabled:
        fill = look::buttonDisabled;
        edge = look::buttonDisabledEdge;
        break;
    case ButtonState::DisabledOn:
        fill = edge = look::accent.withMultipliedAlpha(0.45f);
        break;
    case ButtonState::Rest:
        break;
    }
    g.setColour(fill);
    g.fillEllipse(r);
    g.setColour(edge);
    g.drawEllipse(r.reduced(look::hairline / 2), look::hairline);
}
void group(juce::Graphics &g, juce::Rectangle<float> r) {
    const float radius = std::min(look::radiusGroup, r.getHeight() / 2);
    g.setColour(look::group);
    g.fillRoundedRectangle(r, radius);
    g.setColour(look::groupEdge);
    g.drawRoundedRectangle(r.reduced(look::hairline / 2), radius, look::hairline);
}
void separator(juce::Graphics &g, float x, float top, float height) {
    g.setColour(look::groupSeparator);
    const float inset = std::min(4.f, height / 4);
    g.drawLine(x, top + inset, x, top + height - inset, look::hairline);
}
void groupCell(juce::Graphics &g, juce::Rectangle<float> r, juce::Colour fill) {
    g.setColour(fill);
    g.fillRoundedRectangle(r.reduced(2.f), std::min(look::radiusPanel, r.getHeight() / 2 - 2.f));
}
void drawTrackTitle(juce::Graphics &g, juce::Rectangle<int> bounds, const juce::String &title, bool stale) {
    // For a long name, elide the name before the status beside the snowflake.
    if (stale && juce::GlyphArrangement::getStringWidthInt(g.getCurrentFont(), title) > bounds.getWidth()) {
        const juce::String suffix(" stale");
        const auto width = juce::GlyphArrangement::getStringWidthInt(g.getCurrentFont(), suffix);
        g.drawText(suffix, bounds.removeFromRight(width), juce::Justification::centredLeft);
        g.drawText(title.dropLastCharacters(suffix.length()), bounds, juce::Justification::centredLeft);
        return;
    }
    g.drawText(title, bounds, juce::Justification::centredLeft);
}
void frozenTrackBadge(juce::Graphics &g, juce::Rectangle<float> bounds) {
    g.setColour(look::value);
    g.fillEllipse(bounds);
    g.setColour(look::ink);
    const auto centre = bounds.getCentre();
    const auto radius = bounds.getWidth() * .31f;
    for (const float angle : {0.f, 60.f, 120.f})
        g.drawLine({polar(centre, radius, angle), polar(centre, radius, angle + 180.f)}, 1.f);
}
void automationMark(juce::Graphics &g, juce::Point<int> origin, bool overridden) {
    const auto [x, y] = origin;
    // Draw only the rim on override, leaving the control visible through the centre.
    g.setColour(overridden ? look::textDim : look::ink);
    for (const int row : {0, 5})
        g.fillRect(x + 1, y + row, 4, 1);
    for (const int row : {1, 4}) {
        g.fillRect(x, y + row, 2, 1);
        g.fillRect(x + 4, y + row, 2, 1);
    }
    g.fillRect(x, y + 2, 1, 2);
    g.fillRect(x + 5, y + 2, 1, 2);
    if (overridden) return;
    g.setColour(juce::Colour(255, 77, 71));
    g.fillRect(x + 2, y + 1, 2, 4);
    g.fillRect(x + 1, y + 2, 4, 2);
}
juce::Point<int> knobMarkOrigin(juce::Point<float> centre, float outerRadius) noexcept {
    // Touch the ring at 10:30, including on the larger built-in dials.
    const float inset = (outerRadius + 3.f) / std::sqrt(2.f) + 3.f;
    return centre.translated(-inset, -inset).roundToInt();
}
float ringWidth(float radius) noexcept { return std::max(2.2f, radius * 0.17f); }
juce::Point<int> rotaryMarkOrigin(juce::Rectangle<int> slider) noexcept {
    const auto area = slider.toFloat();
    const auto radius = std::min(area.getWidth(), area.getHeight()) * .5f - 3.f; // LiveLook::drawRotarySlider
    return knobMarkOrigin(area.getCentre(), radius + ringWidth(radius) * .5f);
}
void ringKnob(juce::Graphics &g, juce::Point<float> c, float r, float value, const KnobLook &k) {
    value = std::clamp(value, 0.f, 1.f);
    const float rw = ringWidth(r), at = kKnobStart + (kKnobEnd - kKnobStart) * value;
    const auto colour = k.colour.value_or(look::value);
    // The ring, then the value along it: from the start, or from the middle for a two-sided knob.
    g.setColour(look::knobRing);
    stroke(g, c, r, kKnobStart, kKnobEnd, rw);
    g.setColour(k.disabled ? colour.withMultipliedAlpha(0.35f) : colour);
    if (k.fromCentre)
        stroke(g, c, r, std::min(0.f, at), std::max(0.f, at) + 0.01f, rw);
    else
        stroke(g, c, r, kKnobStart, at + 0.01f, rw);
    // A modulated knob: a second, thin arc just outside the ring.
    if (k.modulation) {
        g.setColour(look::modulation);
        const float m0 = kKnobStart + (kKnobEnd - kKnobStart) * std::clamp(k.modulation->first, 0.f, 1.f),
                    m1 = kKnobStart + (kKnobEnd - kKnobStart) * std::clamp(k.modulation->second, 0.f, 1.f);
        stroke(g, c, r + rw + 1.5f, m0, m1, 1.6f);
    }
    // The dial, lit from the upper left, lighter under the pointer.
    const float dial = r - rw - 1.5f;
    if (dial > 1.f) {
        const auto high = k.over ? look::knobFaceHoverHigh : look::knobFaceHigh;
        const auto low = k.over ? look::knobFaceHoverLow : look::knobFaceLow;
        juce::ColourGradient face(high, c.x - dial * 0.3f, c.y - dial * 0.44f, low, c.x + dial * 0.9f, c.y + dial * 0.9f,
                                  true);
        g.setGradientFill(face);
        g.fillEllipse(juce::Rectangle<float>(dial * 2, dial * 2).withCentre(c));
        g.setColour(look::knobRing);
        g.drawEllipse(juce::Rectangle<float>(dial * 2, dial * 2).withCentre(c), look::hairline);
    }
    // The needle, from near the centre to short of the ring.
    const float reach = std::max(1.f, r - rw - 3.f);
    g.setColour(k.disabled ? look::knobNeedleOff : look::knobNeedle);
    juce::Path needle;
    needle.startNewSubPath(polar(c, reach * 0.3f, at));
    needle.lineTo(polar(c, reach, at));
    g.strokePath(needle, juce::PathStrokeType(std::max(1.4f, r * 0.09f), juce::PathStrokeType::curved,
                                              juce::PathStrokeType::rounded));
    if (k.automated)
        automationMark(g, knobMarkOrigin(c, r + rw * .5f));
}
void valueBox(juce::Graphics &g, juce::Rectangle<float> r, const juce::String &text, std::optional<float> fill,
              float fontSize) {
    g.setColour(look::boxFill);
    g.fillRoundedRectangle(r, look::radiusBox);
    g.setColour(look::boxEdge);
    g.drawRoundedRectangle(r.reduced(look::hairline / 2), look::radiusBox, look::hairline);
    if (fill) {
        const auto inner = r.reduced(1.f);
        g.setColour(look::value.withAlpha(0.28f));
        g.fillRoundedRectangle(inner.withWidth(inner.getWidth() * std::clamp(*fill, 0.f, 1.f)),
                               std::max(0.f, look::radiusBox - 1.f));
    }
    label(g, r.reduced(3.f, 0.f), text, look::text, fontSize, false);
}
void chooser(juce::Graphics &g, juce::Rectangle<float> r, const juce::String &text, float fontSize, bool enabled) {
    g.setColour(look::buttonRest);
    g.fillRoundedRectangle(r, look::radiusBox);
    g.setColour(look::buttonEdge);
    g.drawRoundedRectangle(r.reduced(look::hairline / 2), look::radiusBox, look::hairline);
    label(g, r.withTrimmedLeft(6.f).withTrimmedRight(16.f), text, enabled ? look::text : look::textDim, fontSize, false,
          juce::Justification::centredLeft, true);
    juce::Path arrow;
    const float ax = r.getRight() - 12.f, ay = r.getCentreY() - 2.f;
    arrow.startNewSubPath(ax, ay);
    arrow.lineTo(ax + 3.5f, ay + 3.5f);
    arrow.lineTo(ax + 7.f, ay);
    g.setColour(look::textDim);
    g.strokePath(arrow, juce::PathStrokeType(look::line, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}
juce::Rectangle<float> oneOfCell(juce::Rectangle<float> r, int count, int index) noexcept {
    const float w = r.getWidth() / static_cast<float>(std::max(1, count));
    return {r.getX() + w * static_cast<float>(index), r.getY(), w, r.getHeight()};
}
juce::Rectangle<float> oneOfCell(juce::Rectangle<float> r, const juce::StringArray &labels, int index, float fontSize) {
    // Each choice as wide as its label wants, the box shared in that proportion, so a long one
    // ("Auto") is not cut where a short one ("In") has room to spare.
    const auto font = look::font(fontSize, true);
    float total = 0, before = 0, own = 0;
    for (int i = 0; i < labels.size(); ++i) {
        const float want = juce::GlyphArrangement::getStringWidth(font, labels[i]) + 2 * look::hairline;
        if (i < index)
            before += want;
        if (i == index)
            own = want;
        total += want;
    }
    if (total <= 0)
        return oneOfCell(r, labels.size(), index);
    const float scale = r.getWidth() / total;
    return {r.getX() + before * scale, r.getY(), own * scale, r.getHeight()};
}
void oneOf(juce::Graphics &g, juce::Rectangle<float> r, const juce::StringArray &labels, int lit, float fontSize) {
    const float radius = std::min(look::radiusPanel, r.getHeight() / 2);
    g.setColour(look::group);
    g.fillRoundedRectangle(r, radius);
    g.setColour(look::groupEdge);
    g.drawRoundedRectangle(r.reduced(look::hairline / 2), radius, look::hairline);
    for (int i = 0; i < labels.size(); ++i) {
        const auto cell = oneOfCell(r, labels, i, fontSize);
        if (i == lit) {
            const float inset = std::min(2.f, cell.getHeight() / 8);
            g.setColour(look::accent);
            g.fillRoundedRectangle(cell.reduced(inset), std::min(look::radiusBox, cell.getHeight() / 2 - inset));
        }
        label(g, cell, labels[i], i == lit ? look::ink : look::textDim, fontSize, true);
    }
}
void toggleSwitch(juce::Graphics &g, juce::Rectangle<float> r, bool on, bool enabled) {
    const float radius = r.getHeight() / 2, knob = std::max(1.f, radius - 2.f);
    g.setColour(on ? look::accent : look::switchOff);
    g.fillRoundedRectangle(r, radius);
    if (!on) {
        g.setColour(look::boxEdge);
        g.drawRoundedRectangle(r.reduced(look::hairline / 2), radius, look::hairline);
    }
    const float cx = on ? r.getRight() - radius : r.getX() + radius;
    g.setColour(on ? look::ink : look::textDim);
    g.fillEllipse(juce::Rectangle<float>(knob * 2, knob * 2).withCentre({cx, r.getCentreY()}));
    if (!enabled) {
        g.setColour(look::buttonDisabled.withAlpha(0.6f));
        g.fillRoundedRectangle(r, radius);
    }
}
juce::Rectangle<float> tabCell(juce::Rectangle<float> r, int count, int index) noexcept {
    return oneOfCell(r.reduced(3.f), count, index);
}
void tabs(juce::Graphics &g, juce::Rectangle<float> r, const juce::StringArray &labels, int current, float fontSize) {
    g.setColour(look::tabsBack);
    g.fillRoundedRectangle(r, std::min(look::radiusPanel + 1.f, r.getHeight() / 2));
    for (int i = 0; i < labels.size(); ++i) {
        const auto cell = tabCell(r, labels.size(), i);
        if (i == current) {
            g.setColour(look::tabOn);
            g.fillRoundedRectangle(cell, look::radiusControl);
            g.setColour(look::tabOnEdge);
            g.drawRoundedRectangle(cell.reduced(look::hairline / 2), look::radiusControl, look::hairline);
        }
        label(g, cell, labels[i], i == current ? look::text : look::textDim, fontSize, i == current);
    }
}
} // namespace adi::ui::controls
