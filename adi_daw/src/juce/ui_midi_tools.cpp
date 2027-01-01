// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_midi_tools.hpp"
#include "ui_clipview.hpp"
#include "ui_controls.hpp"
#include "ui_shell.hpp"
#include <algorithm>
#include <cmath>

namespace adi::ui {
namespace {
constexpr double kPointSpacing = .0001;
const std::array voiceColours{look::meterLevel, look::record, look::value, look::lock};

void valueBox(juce::Slider& slider, const juce::String& title, int minimum, int maximum) {
    slider.setTitle(title);
    slider.setTooltip(title);
    slider.setSliderStyle(juce::Slider::LinearBar);
    slider.setTextBoxStyle(juce::Slider::TextBoxLeft, false, 48, 16);
    setSliderRange(slider, minimum, maximum, 1.);
}
int integer(const juce::Slider& slider) {
    return static_cast<int>(std::lround(slider.getValue()));
}
bool resetKey(const juce::KeyPress& key) {
    const auto code = key.getKeyCode();
    return (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) &&
           !key.getModifiers().isAnyModifierKeyDown();
}
} // namespace

void MidiToolPanel::DiagramButton::paintButton(juce::Graphics& g, bool highlighted, bool pressed) {
    const auto area = getLocalBounds().toFloat();
    const auto centre = area.getCentre();
    if (getToggleState()) {
        const auto colour = findColour(buttonOnColourId);
        g.setColour(pressed ? colour.darker(.15f) : highlighted ? colour.brighter(.12f) : colour);
        g.fillRoundedRectangle(area, 3.f);
        g.setColour(look::ink);
        g.setFont(look::font(look::fontBody, true));
        g.drawText(getButtonText(), getLocalBounds(), juce::Justification::centred);
        return;
    }
    juce::TextButton::paintButton(g, highlighted, pressed);
    if (getButtonText().isNotEmpty()) return;
    g.setColour(look::text);
    if (getComponentID() == "rotation") {
        for (const auto p : {centre, centre.translated(-4.f, -4.f), centre.translated(4.f, -4.f),
                             centre.translated(-4.f, 4.f), centre.translated(4.f, 4.f)})
            g.fillEllipse(p.x - 1.25f, p.y - 1.25f, 2.5f, 2.5f);
    } else {
        const float dy = getComponentID() == "raise" ? -3.f : 3.f;
        juce::Path arrow;
        arrow.addTriangle(centre.x - 4.f, centre.y - dy, centre.x, centre.y + dy, centre.x + 4.f, centre.y - dy);
        g.fillPath(arrow);
    }
}

bool MidiToolPanel::Parameter::keyPressed(const juce::KeyPress& key) {
    if (resetKey(key)) {
        setValue(resetSetting, juce::sendNotificationSync);
        return true;
    }
    return ValueSlider::keyPressed(key);
}

MidiToolPanel::MidiToolPanel(ClipViewPanel& owner)
    : panel_(owner), shaper_(owner.root.commands().velocityShaper), rhythm_(owner.root.commands().euclidean) {
    setTitle("MIDI Tools");
    for (auto* button : {&reset, &automatic, &accept, &pattern, &voices}) addAndMakeVisible(button);
    for (auto* button : {&randomize, &up, &down}) addAndMakeVisible(button);
    randomize.setComponentID("rotation");
    up.setComponentID("raise");
    down.setComponentID("lower");
    addAndMakeVisible(low);
    addAndMakeVisible(high);
    addAndMakeVisible(amount);
    addAndMakeVisible(offset);
    for (auto* control : {&low, &high, &amount, &offset}) control->setWantsKeyboardFocus(true);
    low.resetSetting = 1;
    high.resetSetting = 127;
    valueBox(low, "Minimum Velocity", 1, 127);
    valueBox(high, "Maximum Velocity", 1, 127);
    low.onValueChange = [this] { shaper_.low = std::min(integer(low), shaper_.high); change(); };
    high.onValueChange = [this] { shaper_.high = std::max(integer(high), shaper_.low); change(); };
    amount.onValueChange = [this] {
        if (generate_) rhythm_.steps = integer(amount);
        else shaper_.loops = integer(amount);
        change();
    };
    offset.onValueChange = [this] {
        if (generate_) rhythm_.density = integer(offset);
        else shaper_.rotate = integer(offset);
        change();
    };
    addAndMakeVisible(division);
    division.setTitle("Division");
    division.onChange = [this] {
        if (division.getSelectedId() == 0) return;
        (generate_ ? rhythm_.division : shaper_.division) = division.getSelectedId() - 1;
        change();
    };
    automatic.onClick = [this] {
        auto& on = autoApply_[generate_ ? 1u : 0u];
        on = !on;
        if (on) change();
        else { cancel(); sync(); }
    };
    accept.onClick = [this] { apply(); };
    reset.onClick = [this] {
        // Otherwise finish() can regenerate a pending preview from the reset controls.
        cancel();
        if (generate_) rhythm_ = {};
        else shaper_ = {};
        sync();
    };
    pattern.onClick = [this] { voices_ = false; activate(); };
    voices.onClick = [this] { voices_ = true; activate(); };
    down.onClick = [this] { transpose(-1); };
    up.onClick = [this] { transpose(1); };
    down.setTooltip("Lower all pitches");
    up.setTooltip("Raise all pitches");
    randomize.setTooltip("Randomize Rotation");
    randomize.setTitle("Randomize Rotation");
    up.setTitle("Raise all pitches");
    down.setTitle("Lower all pitches");
    randomize.onClick = [this] {
        for (auto& part : rhythm_.voices) part.rotation = random_.nextInt(16);
        change();
    };
    for (std::size_t i = 0; i < enabled.size(); ++i) {
        addAndMakeVisible(enabled[i]);
        enabled[i].setButtonText(juce::String(static_cast<int>(i) + 1));
        enabled[i].setColour(juce::TextButton::buttonOnColourId, voiceColours[i]);
        enabled[i].onClick = [this, i] { auto& part = rhythm_.voices[i]; part.on = !part.on; change(); };
        addAndMakeVisible(pitch[i]);
        addAndMakeVisible(velocity[i]);
        addAndMakeVisible(rotation[i]);
        for (auto* control : {&pitch[i], &velocity[i], &rotation[i]}) control->setWantsKeyboardFocus(true);
        pitch[i].resetSetting = 36;
        velocity[i].resetSetting = 100;
        valueBox(pitch[i], "Pitch", 0, 127);
        pitch[i].textFromValueFunction = [](double v) {
            return juce::String(noteName(static_cast<int>(v)));
        };
        pitch[i].valueFromTextFunction = [this, i](const juce::String& input) {
            const auto value = input.trim();
            if (value.isNotEmpty() && value.containsOnly("0123456789")) return value.getDoubleValue();
            for (int key = 0; key < 128; ++key)
                if (value.equalsIgnoreCase(juce::String(noteName(key)))) return static_cast<double>(key);
            return pitch[i].getValue();
        };
        valueBox(velocity[i], "Velocity", 1, 127);
        pitch[i].onValueChange = [this, i] {
            const int key = integer(pitch[i]);
            const auto* clip = panel_.details();
            auto& stored = rhythm_.voices[i].key;
            if (clip && clip->scale.local && std::abs(key - stored) == 1)
                stored = midi_tools::nextKey(*clip, stored, key > stored ? 1 : -1);
            else if (clip && clip->scale.local)
                stored = nearestInScale(key, static_cast<int>(clip->scale.root), clip->scale.mask);
            else stored = key;
            change();
        };
        velocity[i].onValueChange = [this, i] { rhythm_.voices[i].velocity = integer(velocity[i]); change(); };
        rotation[i].onValueChange = [this, i] { rhythm_.voices[i].rotation = integer(rotation[i]); change(); };
    }
    // Settings are shared across panels. Revert only the held field, and
    // stop its pointer before another movement can recreate a note preview.
    const auto field = [this](Parameter &box, int &setting, int *generator = nullptr) {
        box.enableDragEscape();
        box.onValueFocus = [&box] { focusIfShowing(box); };
        box.onDragStart = [this, &box, &setting, generator] {
            auto *target = generate_ && generator ? generator : &setting;
            box.onDragEnd = [this, &box, target, original = *target, hadPreview = image() != nullptr] {
                if (!box.isCancellingDrag()) return;
                *target = original;
                clearPreview();
                sync();
                if (hadPreview) prepare();
            };
        };
    };
    field(low, shaper_.low);
    field(high, shaper_.high);
    field(amount, shaper_.loops, &rhythm_.steps);
    field(offset, shaper_.rotate, &rhythm_.density);
    for (std::size_t i = 0; i < pitch.size(); ++i) {
        auto &voice = rhythm_.voices[i];
        field(pitch[i], voice.key);
        field(velocity[i], voice.velocity);
        field(rotation[i], voice.rotation);
    }
    showTool(false);
}

void MidiToolPanel::showTool(bool generate) {
    generate_ = generate;
    amount.resetSetting = generate ? 16 : 1;
    offset.resetSetting = generate ? 8 : 0;
    division.clear(juce::dontSendNotification);
    if (generate) {
        for (const int d : {4, 8, 16, 32}) {
            const auto label = "1/" + juce::String(d);
            division.addItem(label, d + 1);
            division.addItem(label + "T", 3 * d / 2 + 1);
        }
    } else {
        division.addItem("1/16", 17);
        division.addItem("1/8", 9);
        division.addItem("Grid", 1);
    }
    dragging_.reset();
    sync();
}

void MidiToolPanel::transpose(int direction) {
    if (const auto* clip = panel_.details()) {
        for (auto& part : rhythm_.voices) part.key = midi_tools::nextKey(*clip, part.key, direction);
        change();
    }
}

void MidiToolPanel::activate() {
    sync();
    if (image() && (generate_ ? previewRhythm_ != rhythm_ : previewShaper_ != shaper_)) prepare();
}

void MidiToolPanel::sync() {
    constexpr auto quiet = juce::dontSendNotification;
    automatic.setToggleState(autoApply_[generate_ ? 1u : 0u], quiet);
    reset.setEnabled(generate_ ? rhythm_ != midi_tools::Euclidean{} : shaper_ != midi_tools::Shaper{});
    pattern.setToggleState(!voices_, quiet);
    voices.setToggleState(voices_, quiet);
    pattern.setVisible(generate_);
    voices.setVisible(generate_);
    randomize.setVisible(generate_ && !voices_);
    up.setVisible(generate_ && voices_);
    down.setVisible(generate_ && voices_);
    low.setVisible(!generate_);
    high.setVisible(!generate_);
    low.setValue(shaper_.low, quiet);
    high.setValue(shaper_.high, quiet);
    valueBox(amount, generate_ ? "Steps" : "Loop", generate_ ? 2 : 1, 16);
    valueBox(offset, generate_ ? "Density" : "Rotate", generate_ ? 1 : 0, generate_ ? 16 : 255);
    amount.setValue(generate_ ? rhythm_.steps : shaper_.loops, quiet);
    offset.setValue(generate_ ? rhythm_.density : shaper_.rotate, quiet);
    division.setSelectedId(1 + (generate_ ? rhythm_.division : shaper_.division), quiet);
    for (std::size_t i = 0; i < enabled.size(); ++i) {
        const auto& part = rhythm_.voices[i];
        enabled[i].setVisible(generate_);
        enabled[i].setToggleState(part.on, quiet);
        pitch[i].setVisible(generate_ && voices_);
        velocity[i].setVisible(generate_ && voices_);
        rotation[i].setVisible(generate_ && !voices_);
        pitch[i].setValue(part.key, quiet);
        velocity[i].setValue(part.velocity, quiet);
        valueBox(rotation[i], "Rotation", 0, 15);
        rotation[i].setValue(part.rotation, quiet);
    }
    resized();
    repaint();
}

const engine::ClipDetails* MidiToolPanel::image() const noexcept {
    return preview_.image ? &*preview_.image : nullptr;
}
void MidiToolPanel::cancel() {
    for (auto *child : getChildren())
        if (auto *field = dynamic_cast<Parameter *>(child); field && field->cancelValueDrag()) break;
    dragging_.reset(); // A held point must not bring the cancelled notes back.
    clearPreview();
}
void MidiToolPanel::clearPreview() {
    if (!image()) return;
    preview_ = {};
    panel_.repaint();
    panel_.notes.repaint();
}
bool MidiToolPanel::prepare() {
    clearPreview();
    const auto* clip = panel_.details();
    if (!clip || !panel_.midi()) return false;
    const auto& editor = panel_.notes;
    const auto selection = editor.timeSelection();
    const auto grid = editor.gridTicks();
    const auto edit = generate_ ? midi_tools::generate(*clip, rhythm_, selection, grid)
                                : midi_tools::shape(*clip, shaper_, editor.selected(), selection, grid);
    preview_ = midi_tools::preview(panel_.root.editStore(), *clip, edit);
    if (generate_) previewRhythm_ = rhythm_;
    else previewShaper_ = shaper_;
    if (!preview_.diff.ok) {
        panel_.root.say(preview_.diff.error);
        return false;
    }
    panel_.notes.repaint();
    panel_.repaint();
    return true;
}
void MidiToolPanel::change() {
    sync();
    if (automatic.getToggleState()) prepare();
}
bool MidiToolPanel::finish() {
    if (!image()) return true;
    // A click can return here without a key or menu activating this window first.
    activate();
    if (!image()) return false;
    auto pending = std::move(preview_.diff);
    preview_ = {};
    const bool applied = panel_.root.commitNoteDiff(std::move(pending));
    panel_.reread();
    return applied;
}
bool MidiToolPanel::apply() {
    return (image() || prepare()) && finish();
}
bool MidiToolPanel::keyPressed(const juce::KeyPress& key) {
    if (resetKey(key) && hasKeyboardFocus(true)) {
        // Both tools start at 1/16. The chooser reserves ID 1 for Grid.
        if (division.hasKeyboardFocus(true))
            division.setSelectedId(16 + 1, juce::sendNotificationSync);
        // Buttons have no value to reset. Keep Delete away from the clip and its notes.
        return true;
    }
    if (key.getKeyCode() == juce::KeyPress::escapeKey) {
        for (auto *child : getChildren())
            if (auto *field = dynamic_cast<Parameter *>(child); field && field->cancelValueDrag()) return true;
        if (image() || dragging_) { cancel(); return true; }
    }
    if (key.getKeyCode() == juce::KeyPress::returnKey && key.getModifiers().isCommandDown()) {
        apply();
        return true;
    }
    return false;
}

// The graph sits between the tool name and its three timing controls.
juce::Rectangle<int> MidiToolPanel::graph() const {
    return {5, 26, getWidth() - 54, std::max(18, getHeight() - 96)};
}

void MidiToolPanel::resized() {
    if (getWidth() < 120 || getHeight() < 100) return;
    const int w = getWidth(), h = getHeight(), third = w / 3;
    reset.setBounds(w - 48, 0, 48, 18);
    automatic.setBounds(0, h - 19, w / 2 - 2, 19);
    accept.setBounds(w / 2 + 2, h - 19, w - w / 2 - 2, 19);
    amount.setBounds(0, h - 43, third - 2, 18);
    offset.setBounds(third, h - 43, third - 2, 18);
    division.setBounds(2 * third, h - 43, w - 2 * third, 18);
    high.setBounds(w - 41, 25, 41, 18);
    low.setBounds(w - 41, graph().getBottom() - 17, 41, 18);
    pattern.setBounds(0, 22, w / 2, 17);
    voices.setBounds(w / 2, 22, w - w / 2, 17);
    const int row = std::max(15, (h - 116) / 4);
    const int centre = 55 + row * 2;
    randomize.setBounds(41, (h - 20) / 2 - 9, 18, 18);
    up.setBounds(0, centre - 20, 19, 18);
    down.setBounds(0, centre + 2, 19, 18);
    for (int i = 0; i < 4; ++i) {
        const auto n = static_cast<std::size_t>(i);
        const int y = 55 + row * i;
        enabled[n].setBounds(voices_ ? 22 : 102, y, 18, row - 2);
        pitch[n].setBounds(43, y, 58, row - 2);
        velocity[n].setBounds(104, y, w - 104, row - 2);
        rotation[n].setBounds(123, y, w - 123, row - 2);
    }
}

void MidiToolPanel::paint(juce::Graphics& g) {
    const int w = getWidth(), h = getHeight(), third = w / 3;
    g.setFont(look::font(look::fontBody, true));
    g.setColour(look::text);
    g.drawText(generate_ ? "Euclidean" : "Velocity Shaper", 0, 0, w - 50, 18, juce::Justification::centredLeft);
    g.setFont(look::font(look::fontCaption));
    const auto label = [&](const char* text, int x, int y, int width) {
        g.drawText(text, x, y, width, 15, juce::Justification::centred);
    };
    label(generate_ ? "Steps" : "Loop", 0, h - 59, third);
    label(generate_ ? "Density" : "Rotate", third, h - 59, third);
    label("Division", 2 * third, h - 59, w - 2 * third);
    if (!generate_) {
        const auto area = graph().toFloat();
        g.setColour(look::display);
        g.fillRect(area.expanded(4.f));
        g.setColour(look::text.withAlpha(.25f));
        g.drawRect(area, 1.f);
        g.drawVerticalLine(graph().getCentreX(), area.getY(), area.getBottom());
        g.drawHorizontalLine(graph().getCentreY(), area.getX(), area.getRight());
        g.setColour(look::value);
        juce::Point<float> previous;
        for (const auto& point : shaper_.points) {
            juce::Point<float> p{area.getX() + static_cast<float>(point.time) * area.getWidth(),
                                 area.getBottom() - static_cast<float>(point.value) * area.getHeight()};
            if (point.time > 0.) g.drawLine({previous, p}, 1.6f);
            g.fillEllipse(p.x - 3.f, p.y - 3.f, 6.f, 6.f);
            previous = p;
        }
        return;
    }
    if (voices_) {
        label("Pitch", 43, 40, 58);
        label("Velocity", 104, 40, w - 104);
        return;
    }
    label("Rotation", 119, 40, w - 119);
    const auto centre = randomize.getBounds().getCentre().toFloat();
    g.setColour(look::display);
    g.fillRoundedRectangle(1.f, 43.f, 98.f, static_cast<float>(h - 106), 3.f);
    const float arc = juce::MathConstants<float>::twoPi / static_cast<float>(rhythm_.steps);
    const float outer = std::clamp(static_cast<float>(h - 112) * .5f, 26.f, 46.f);
    for (int v = 0; v < 4; ++v) {
        const float radius = outer - (outer - 16.f) * static_cast<float>(v) / 3.f;
        for (int step = 0; step < rhythm_.steps; ++step) {
            const auto colour = voiceColours[static_cast<std::size_t>(v)];
            g.setColour(midi_tools::hit(rhythm_, v, step) ? colour : look::text.withAlpha(.18f));
            const auto start = static_cast<float>(step) * arc;
            juce::Path path;
            path.addCentredArc(centre.x, centre.y, radius, radius, 0.f, start, start + arc * .75f, true);
            g.strokePath(path, juce::PathStrokeType(2.5f));
        }
    }
}

void MidiToolPanel::mouseDown(const juce::MouseEvent& event) {
    const auto area = graph();
    if (generate_ || area.isEmpty() || !area.expanded(4).contains(event.getPosition())) return;
    auto& points = shaper_.points;
    if (points.size() < 2) return;
    // Near-vertical segments can have two points in the same pixel column.
    auto it = points.end();
    double nearest = 25.; // five pixels, squared
    for (auto candidate = points.begin(); candidate != points.end(); ++candidate) {
        const double dx = event.x - area.getX() - candidate->time * area.getWidth();
        const double dy = area.getBottom() - event.y - candidate->value * area.getHeight();
        const double distance = dx * dx + dy * dy;
        if (distance <= nearest) {
            nearest = distance;
            it = candidate;
        }
    }
    if (it == points.end()) {
        if (event.mods.isPopupMenu()) return;
        const double x = std::clamp(static_cast<double>(event.x - area.getX()) / area.getWidth(), 0., 1.);
        const auto next = std::upper_bound(points.begin() + 1, points.end() - 1, x,
                                           [](double at, const auto& point) { return at < point.time; });
        if ((next - 1)->time + kPointSpacing > next->time - kPointSpacing) return;
        it = points.insert(next, {x, 0.});
    }
    if (event.mods.isPopupMenu()) {
        if (it != points.begin() && it + 1 != points.end()) { points.erase(it); change(); }
        return;
    }
    dragging_ = static_cast<std::size_t>(it - points.begin());
    movePoint(event.getPosition());
}
void MidiToolPanel::mouseDrag(const juce::MouseEvent& event) { movePoint(event.getPosition()); }
void MidiToolPanel::mouseUp(const juce::MouseEvent& event) {
    if (event.getPosition() != dragLast_) movePoint(event.getPosition());
    dragging_.reset();
}
void MidiToolPanel::movePoint(juce::Point<int> p) {
    if (!dragging_ || *dragging_ >= shaper_.points.size()) return;
    dragLast_ = p;
    const auto i = *dragging_;
    const auto area = graph();
    auto& points = shaper_.points;
    if (i != 0 && i + 1 < points.size()) {
        const double low = points[i - 1].time + kPointSpacing;
        const double high = points[i + 1].time - kPointSpacing;
        if (low <= high)
            points[i].time = std::clamp(static_cast<double>(p.x - area.getX()) / area.getWidth(), low, high);
    }
    points[i].value = std::clamp(static_cast<double>(area.getBottom() - p.y) / area.getHeight(), 0., 1.);
    change();
}
} // namespace adi::ui
