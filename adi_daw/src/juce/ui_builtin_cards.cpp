// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_builtin_cards.hpp"
#include "ui_devices.hpp"
#include "ui_shell.hpp"
#include "adi/ui/shared_analysis.hpp"
#include "builtin_cards/eq.hpp"
#include "builtin_cards/multiband_dynamics.hpp"
#include "builtin_cards/utility.hpp"
#include "builtin_cards/overdrive.hpp"
#include "builtin_cards/redux.hpp"
#include "builtin_cards/echo.hpp"
#include "builtin_cards/hybrid_reverb.hpp"
#include "builtin_cards/chorus_ensemble.hpp"
#include "builtin_cards/phaser_flanger.hpp"
#include "builtin_cards/shifter.hpp"
#include "builtin_cards/resonators.hpp"
#include "builtin_cards/vocoder.hpp"
#include "builtin_cards/shaper.hpp"
#include "builtin_cards/oneshot.hpp"
#include "builtin_cards/sampler.hpp"
#include "builtin_cards/chord_comb.hpp"
#include "builtin_cards/color_cab.hpp"
#include "builtin_cards/delay.hpp"
#include "builtin_cards/auto_filter.hpp"
#include "builtin_cards/saturator.hpp"
#include "builtin_cards/reverb.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace adi::ui {
namespace builtin_card {
const panel::Record *record(const DevicePanelData &device, std::string_view id) noexcept {
    if (id.empty()) return nullptr;
    const auto &parameters = device.parameters();
    const auto found = std::find_if(parameters.begin(), parameters.end(), [id](const auto &item) { return item.id == id; });
    return found == parameters.end() ? nullptr : &*found;
}
double value(const DevicePanelData &device, std::string_view id, double fallback) noexcept {
    const auto *item = record(device, id);
    return item && !item->missing ? item->playing : fallback;
}
std::string_view numericId(int index) noexcept {
    struct Digits {
        std::array<char, 5> text{};
        std::size_t length = 0;
    };
    static const auto digits = [] {
        std::array<Digits, 1024> result{};
        for (std::size_t id = 0; id < result.size(); ++id) {
            auto valueToWrite = id;
            auto &entry = result[id];
            do {
                entry.text[entry.length++] = static_cast<char>('0' + valueToWrite % 10);
                valueToWrite /= 10;
            } while (valueToWrite);
            std::reverse(entry.text.begin(), entry.text.begin() + static_cast<std::ptrdiff_t>(entry.length));
        }
        return result;
    }();
    // Keep the length explicit: the old C-string view made GCC 15 prove a NUL
    // terminator for every inlined caller of this bounded decimal table.
    return index >= 0 && static_cast<std::size_t>(index) < digits.size()
        ? std::string_view(digits[static_cast<std::size_t>(index)].text.data(),
                           digits[static_cast<std::size_t>(index)].length) : std::string_view();
}
const Profile *profileFor(std::string_view uid) noexcept {
    static constexpr std::array profiles{&eq, &multibandDynamics, &utility, &overdrive, &redux, &echo, &hybridReverb, &chorusEnsemble,
        &phaserFlanger, &shifter, &resonators, &vocoder, &shaper, &oneShot, &sampler, &chordComb, &reverb, &saturator, &autoFilter, &delay, &colorCab};
    const auto found = std::find_if(profiles.begin(), profiles.end(), [&](const auto *item) { return item->uid == uid; });
    return found != profiles.end() ? *found : nullptr;
}
} // namespace builtin_card
namespace {
using builtin_card::Style;
using builtin_card::Area;
using builtin_card::Control;
using builtin_card::Handle;

const juce::Colour cardInk{0xffebeef4}, cardDim{0xffa8afbd}, cardOrange{0xffffab40}, cardBlue{0xff4dbfe3};
const juce::Colour cardBorder{0xff3c3e46}, cardWell{0xff16171b};
const juce::Colour cardTop{0xff2b2c31}, cardBottom{0xff1a1b20};
juce::String cardString(std::string_view text) {
    return text.empty() ? juce::String{} : juce::String::fromUTF8(text.data(), static_cast<int>(text.size()));
}
juce::String cardReadout(const juce::String &text) {
    if (text.endsWith(" dB") && !text.containsIgnoreCase("inf") && std::abs(text.getDoubleValue()) < .001)
        return "0.0 dB";
    if (text.endsWith(" Hz") && text.getDoubleValue() >= 1000.)
        return juce::String(text.getDoubleValue() / 1000., 2) + " kHz";
    return text;
}
juce::Rectangle<int> place(juce::Rectangle<int> body, Area area) noexcept {
    return {body.getX() + body.getWidth() * area.x / 1000, body.getY() + body.getHeight() * area.y / 1000,
            body.getWidth() * area.w / 1000, body.getHeight() * area.h / 1000};
}
void cardPill(juce::Graphics &graphics, juce::Rectangle<float> bounds, bool on, juce::Colour tint, float opacity) {
    if (bounds.isEmpty()) return;
    const auto radius = bounds.getHeight() * .48f;
    if (on) {
        graphics.setColour(tint.withAlpha(.18f * opacity));
        graphics.fillRoundedRectangle(bounds.expanded(2.f), radius + 2.f);
    }
    graphics.setColour((on ? tint : cardWell).withMultipliedAlpha(opacity));
    graphics.fillRoundedRectangle(bounds, radius);
    graphics.setColour((on ? tint.brighter(.25f) : cardBorder).withMultipliedAlpha(opacity));
    graphics.drawRoundedRectangle(bounds, radius, .7f);
}
class CardButton final : public juce::TextButton {
  public:
    juce::Colour tint = cardOrange;
    void paintButton(juce::Graphics &graphics, bool over, bool down) override {
        const auto bounds = getLocalBounds().toFloat().reduced(1.f);
        const bool on = getToggleState();
        juce::Graphics::ScopedSaveState state(graphics);
        const auto opacity = isEnabled() ? 1.f : .42f;
        cardPill(graphics, bounds, on, down ? tint.darker(.15f) : tint, opacity);
        graphics.setColour((on ? juce::Colours::black : over ? cardInk.brighter() : cardInk).withMultipliedAlpha(opacity));
        graphics.setFont(look::font(std::clamp(bounds.getHeight() * .64f, 8.f, 12.f), on));
        graphics.drawFittedText(getButtonText(), bounds.toNearestInt().reduced(2, 0), juce::Justification::centred, 1, .65f);
    }
};
void knob(juce::Graphics &graphics, juce::Rectangle<float> area, float amount, juce::Colour tint, bool hero,
          float opacity, const panel::Record &parameter) {
    const float radius = .5f * std::min(area.getWidth(), area.getHeight());
    if (radius < 3.f) return;
    const auto center = area.getCentre();
    const float angleBegin = juce::MathConstants<float>::pi * 1.23f;
    const float angleEnd = angleBegin + juce::MathConstants<float>::pi * 1.54f;
    const float angle = angleBegin + amount * (angleEnd - angleBegin);
    const float stroke = std::clamp(radius * (hero ? .14f : .105f), 1.4f, 5.8f);
    const float ring = radius - stroke;
    const auto centerBounds = area.withSizeKeepingCentre(ring * 1.56f, ring * 1.56f);
    graphics.setColour(juce::Colours::black.withAlpha(.72f * opacity));
    graphics.fillEllipse(centerBounds.translated(0.f, 2.f));
    graphics.setGradientFill(juce::ColourGradient{juce::Colour(0xff42454d).withAlpha(opacity), centerBounds.getX(),
        centerBounds.getY(), juce::Colour(0xff18191d).withAlpha(opacity), centerBounds.getRight(), centerBounds.getBottom(), false});
    graphics.fillEllipse(centerBounds);
    graphics.setColour(juce::Colour(0xff101114).withAlpha(opacity));
    graphics.drawEllipse(centerBounds, .85f);
    juce::Path arc;
    arc.addCentredArc(center.x, center.y, ring, ring, 0.f, angleBegin, angleEnd, true);
    graphics.setColour(juce::Colour(0xff101114).withAlpha(opacity));
    graphics.strokePath(arc, juce::PathStrokeType(stroke + 2.f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    graphics.setColour(cardBorder.withAlpha(opacity));
    graphics.strokePath(arc, juce::PathStrokeType(stroke, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    if (amount > .001f) {
        arc.clear();
        arc.addCentredArc(center.x, center.y, ring, ring, 0.f, angleBegin, angle, true);
        graphics.setColour(tint.withAlpha(.14f * opacity));
        graphics.strokePath(arc, juce::PathStrokeType(stroke + 5.f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        graphics.setColour(tint.withAlpha(opacity));
        graphics.strokePath(arc, juce::PathStrokeType(stroke, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    graphics.setColour(tint.withAlpha(opacity));
    graphics.drawLine({center.getPointOnCircumference(ring * .6f, angle),
                       center.getPointOnCircumference(ring * .75f, angle)}, hero ? 2.f : 1.2f);
    if (parameter.automated)
        controls::automationMark(graphics, controls::knobMarkOrigin(center, ring + stroke * .5f), parameter.overridden);
}
} // namespace

struct ParameterControl::CardControl {
    const Control *style = nullptr;
    juce::Colour tint = cardOrange;
    juce::String display;
    std::function<void()> choose;
    std::vector<std::unique_ptr<CardButton>> choices;
};

void ParameterControl::setCardControl(const Control *style, std::uint32_t tint, juce::String readout,
                                      std::function<void()> choose) {
    if (!style) {
        if (!cardControl_) return;
        cardControl_.reset();
        slider.setSkewFactor(1);
        slider.setAlpha(1.f);
        toggle.setAlpha(1.f);
        menu.setAlpha(1.f);
        name.setVisible(true);
        value.setVisible(true);
        if (record) present(*record, defaultValue);
        resized();
        return;
    }
    if (!cardControl_) cardControl_ = std::make_shared<CardControl>();
    auto &visual = *cardControl_;
    if (visual.style != style) {
        visual.choices.clear();
        visual.style = style;
        slider.setSkewFactorFromMidPoint(style->dialCentre);
    }
    visual.tint = tint ? juce::Colour(tint) : style->style == Style::Mod ? cardBlue : cardOrange;
    visual.display = std::move(readout);
    visual.choose = std::move(choose);
    name.setVisible(false);
    value.setVisible(false);
    slider.setAlpha(0.f);
    toggle.setAlpha(0.f);
    menu.setAlpha(0.f);
    if (style->style == Style::Choices && visual.choices.empty() && record) {
        const auto count = style->choices.empty()
            ? std::clamp(record->stepCount, 2, 32) : static_cast<int>(style->choices.size());
        for (int choiceIndex = 0; choiceIndex < count; ++choiceIndex) {
            auto option = std::make_unique<CardButton>();
            const auto index = static_cast<std::size_t>(choiceIndex);
            option->setButtonText(!style->choices.empty() ? cardString(style->choices[index])
                : index < record->choiceLabels.size() ? juce::String(record->choiceLabels[index]) : juce::String(choiceIndex + 1));
            option->setTitle(option->getButtonText());
            option->addMouseListener(this, false);
            option->onClick = [this, amount = style->choiceValue(index, static_cast<std::size_t>(count))] {
                const SafePointer<ParameterControl> safe(this);
                setOnce(amount);
                if (safe) refreshCardChoices();
            };
            addAndMakeVisible(*option);
            visual.choices.push_back(std::move(option));
        }
    }
    layoutCardControl();
    refreshCardChoices();
    repaint();
}
bool ParameterControl::layoutCardControl() {
    if (!cardControl_ || !record) return false;
    const auto kind = cardControl_->style->style;
    const bool useChoices = kind == Style::Choices;
    const bool useToggle = !useChoices && record->shape == panel::Shape::Switch && kind != Style::Field;
    const bool useMenu = !useChoices && record->shape == panel::Shape::Menu && kind == Style::Menu;
    slider.setVisible(!useChoices && !useToggle && !useMenu);
    toggle.setVisible(useToggle);
    menu.setVisible(useMenu);
    const auto bounds = getLocalBounds();
    name.setBounds(0, 0, 0, 0);
    value.setBounds(bounds);
    slider.setBounds(bounds);
    toggle.setBounds(bounds);
    menu.setBounds(bounds);
    const auto count = static_cast<int>(cardControl_->choices.size());
    const auto columns = cardControl_->style->choiceColumns > 0 ? cardControl_->style->choiceColumns : count;
    const auto rows = columns > 0 ? (count + columns - 1) / columns : 1;
    for (int index = 0; index < count; ++index) {
        const int column = index % columns, row = index / columns;
        const int start = getWidth() * column / columns, finish = getWidth() * (column + 1) / columns;
        const int top = getHeight() * row / rows, bottom = getHeight() * (row + 1) / rows;
        cardControl_->choices[static_cast<std::size_t>(index)]->setBounds(start, top, finish - start, bottom - top);
    }
    return true;
}
void ParameterControl::chooseCardControl() {
    if (cardControl_ && cardControl_->choose) {
        const auto choose = cardControl_->choose;
        choose();
    }
}
void ParameterControl::refreshCardChoices() {
    if (!cardControl_ || !record) return;
    const auto last = static_cast<double>(cardControl_->choices.empty() ? 0 : cardControl_->choices.size() - 1);
    const auto selected = static_cast<std::size_t>(std::round(record->playing * last));
    for (std::size_t index = 0; index < cardControl_->choices.size(); ++index) {
        auto &button = *cardControl_->choices[index];
        button.tint = cardControl_->tint;
        const auto positions = cardControl_->style->positions;
        const bool active = positions.size() == cardControl_->choices.size()
            ? std::abs(positions[index] - record->playing) < 1.e-5 : index == selected;
        button.setToggleState(active, juce::dontSendNotification);
    }
}
void ParameterControl::paintOverChildren(juce::Graphics &g) {
    if (!record || !record->automated) return;
    if (cardControl_) {
        // Only the choice buttons paint over the card. The other controls use the painted geometry below.
        if (!cardControl_->choices.empty())
            controls::automationMark(g, {2, 2}, record->overridden);
        return;
    }
    const auto origin = slider.isVisible() ? controls::rotaryMarkOrigin(slider.getBounds())
        : (toggle.isVisible() ? toggle.getPosition() : menu.getPosition()).translated(1, 1);
    controls::automationMark(g, origin, record->overridden);
}
void ParameterControl::paintCardControl(juce::Graphics &graphics) {
    if (!cardControl_ || !record) return;
    const auto &visual = *cardControl_;
    const auto kind = visual.style->style;
    if (kind == Style::Choices) return;
    juce::Graphics::ScopedSaveState state(graphics);
    const auto opacity = isEnabled() ? 1.f : .42f;
    const auto bounds = getLocalBounds().reduced(2, 1);
    const auto label = visual.style->label.empty() ? name.getText() : cardString(visual.style->label);
    const auto readout = !visual.display.isEmpty() ? visual.display : cardReadout(value.getText());
    if (kind == Style::Switch || kind == Style::Menu || kind == Style::Field ||
        (record->shape == panel::Shape::Switch && kind != Style::Main)) {
        const bool lit = record->shape == panel::Shape::Switch && record->playing >= .5;
        cardPill(graphics, bounds.toFloat(), lit, visual.tint, opacity);
        graphics.setColour((lit ? juce::Colours::black : cardInk).withAlpha(opacity));
        graphics.setFont(look::font(std::clamp(static_cast<float>(bounds.getHeight()) * .62f, 8.f, 11.5f), lit));
        graphics.drawFittedText(kind == Style::Switch || record->shape == panel::Shape::Switch ? label :
            label.isEmpty() ? readout : label + "  " + readout, bounds.reduced(3, 0), juce::Justification::centred, 1, .6f);
        if (record->automated)
            controls::automationMark(graphics, bounds.getTopLeft().translated(1, 1), record->overridden);
        return;
    }
    auto dial = bounds;
    const bool hero = kind == Style::Main;
    const bool tight = bounds.getHeight() < 36;
    graphics.setFont(look::font(hero ? 11.f : tight ? 8.f : 9.5f));
    graphics.setColour(cardDim.withAlpha(opacity));
    graphics.drawFittedText(label.toUpperCase(), dial.removeFromTop(std::clamp(bounds.getHeight() / 5, 6, 15)),
                            juce::Justification::centred, 1, .7f);
    const bool inside = hero || (dial.getHeight() >= 46 && dial.getWidth() >= 48);
    const auto readoutArea = inside ? dial : dial.removeFromBottom(std::clamp(dial.getHeight() / 4, 7, 13));
    const auto position = slider.valueToProportionOfLength(std::clamp(record->playing, 0., 1.));
    knob(graphics, dial.toFloat(), static_cast<float>(position), visual.tint, hero, opacity, *record);
    graphics.setColour(cardInk.withAlpha(opacity));
    graphics.setFont(look::font(hero ? std::clamp(static_cast<float>(dial.getHeight()) * .20f, 11.f, 18.f) : tight ? 8.5f : 10.f, true));
    const auto textBounds = readoutArea.reduced(inside ? readoutArea.getWidth() / 8 : 1, 0);
    // JUCE's fitting limits glyph compression but does not clip to the text bounds.
    // Character readouts remain inside their own cell even at the minimum card height.
    if (graphics.reduceClipRegion(textBounds))
        graphics.drawFittedText(readout, textBounds, juce::Justification::centred, 1, .5f);
}

struct DevicePanelView::BuiltinCard {
    const builtin_card::Profile *profile = nullptr;
    builtin_card::Selection selection;
    bool opened = false;
    std::uint64_t instance = 0;
    CardButton expand;
    std::unique_ptr<CardButton> sidechain;
    std::array<std::vector<std::unique_ptr<CardButton>>, 3> selectors;
    juce::Rectangle<int> graph, decoration, meter;
    std::weak_ptr<SharedAnalysis> broker;
    SharedAnalysis::Lease analysis;
    SharedAnalysis::Lease::SourcePosition first;
    std::shared_ptr<const SharedAnalysis::Result> reading;
    std::int64_t updateMs = 0;
    struct Drag {
        Handle handle;
        DevicePanelData target;
        std::string single;
        std::optional<engine::ParameterPair> pair;
        std::shared_ptr<const gesture::OwnerToken> owner;
        double last = 0.;
        float pressY = 0.f;
        double initialY = 0.;
        juce::Point<float> lastPoint{};
    };
    std::optional<Drag> drag;
};

void DevicePanelView::presentBuiltinCard() {
    const auto *design = data && !mixCard_ && data->format == "internal" && !data->plugin
        ? builtin_card::profileFor(data->uid) : nullptr;
    if (design && data->uid == "org.adidaw.builtin.oneshot" && builtin_card::value(*data, "1") > .75)
        design = nullptr; // Slice uses the current editor until its sheet is agreed.
    if (design && !data->parameters().empty() &&
        std::none_of(design->face.controls.begin(), design->face.controls.end(), [&](const auto &control) {
            const auto paramId = design->resolve ? design->resolve(control.id, *data, design->initial) : control.id;
            return builtin_card::record(*data, paramId) != nullptr;
        }))
        design = nullptr;
    if (builtinCard_ && (builtinCard_->profile != design || builtinCard_->instance != presentedInstance())) {
        const SafePointer<DevicePanelView> safe(this);
        endBuiltinGraph(true);
        if (!safe) return;
        cancelHeldControls();
        if (!safe) return;
        builtinCard_.reset();
        for (auto &control : controls) control->setCardControl(nullptr);
    }
    if (!design || builtinCard_) return;
    builtinCard_ = std::make_shared<BuiltinCard>();
    auto &card = *builtinCard_;
    card.profile = design;
    card.instance = presentedInstance();
    card.selection = design->initial;
    card.expand.setButtonText(cardString("\xe2\x86\x97"));
    card.expand.setTitle("Open the whole device");
    card.expand.setTooltip("Open the whole device.");
    card.expand.onClick = [this] { setBuiltinCardOpened(!builtinCardOpened()); };
    addChildComponent(card.expand);
}
bool DevicePanelView::builtinCardOpened() const noexcept { return builtinCard_ && builtinCard_->opened; }
bool DevicePanelView::setBuiltinCardOpened(bool requested) {
    if (!builtinCard_ || !validTarget() ||
        (!builtinCard_->profile->opened.width && !builtinCard_->profile->existingOpenedView)) return false;
    const SafePointer<DevicePanelView> safe(this);
    endBuiltinGraph(true);
    if (!safe || !builtinCard_) return false;
    cancelHeldControls();
    if (!safe || !builtinCard_) return false;
    builtinCard_->opened = requested;
    builtinCard_->expand.setButtonText(cardString(requested ? "\xe2\x86\x99" : "\xe2\x86\x97"));
    builtinCard_->expand.setTitle(requested ? "Show the device card" : "Open the whole device");
    builtinCard_->expand.setTooltip(requested ? "Show the device card." : "Open the whole device.");
    strip.resized();
    return true;
}
const builtin_card::View *DevicePanelView::builtinCardView() const noexcept {
    if (!builtinCard_ || (builtinCard_->opened && builtinCard_->profile->existingOpenedView)) return nullptr;
    return builtinCard_->opened ? &builtinCard_->profile->opened : &builtinCard_->profile->face;
}
namespace {
int authoredWidth(const builtin_card::View &view, int height) noexcept {
    const auto scale = std::clamp(static_cast<float>(height - DevicePanelView::kTitleHeight) / 230.f, .68f, 1.45f);
    return juce::roundToInt(static_cast<float>(view.width) * scale);
}
bool expands(const builtin_card::Profile &profile) noexcept {
    return profile.opened.width != 0 || profile.existingOpenedView;
}
std::string_view slotParameter(const builtin_card::Profile &profile, const Control &slot, const DevicePanelData &device,
                               const builtin_card::Selection &selection) noexcept {
    return profile.resolve ? profile.resolve(slot.id, device, selection) : slot.id;
}
bool hasSlot(const builtin_card::Profile &profile, const builtin_card::View &view, const DevicePanelData &device,
             const builtin_card::Selection &selection, std::string_view id) noexcept {
    return std::any_of(view.controls.begin(), view.controls.end(), [&](const auto &slot) {
        return slotParameter(profile, slot, device, selection) == id;
    });
}
} // namespace
int DevicePanelView::builtinCardWidth(int height) const noexcept {
    const auto *view = builtinCardView();
    if (!view || !data) return 0;
    const auto &card = *builtinCard_;
    const int bodyWidth = authoredWidth(*view, height);
    if (view->complete || (!card.opened && expands(*card.profile))) return bodyWidth;
    const auto unplaced = std::count_if(controls.begin(), controls.end(), [&](const auto &control) {
        return !hasSlot(*card.profile, *view, *data, card.selection, control->parameter);
    });
    const int rows = std::max(1, (height - kTitleHeight - 4) / ParameterControl::kHeight);
    return bodyWidth + static_cast<int>((unplaced + rows - 1) / rows) * ParameterControl::kWidth;
}
bool DevicePanelView::layoutBuiltinCard(bool folded) {
    if (!builtinCard_) return false;
    auto &card = *builtinCard_;
    const auto *view = builtinCardView();
    card.expand.setVisible(!folded && expands(*card.profile));
    card.expand.setBounds(getWidth() - (hotSwapButton.isVisible() ? 37 : 20), 1, 16, 15);
    if (card.expand.isVisible()) title.setBounds(title.getBounds().withTrimmedRight(17));
    if (!view || folded || !data) {
        if (card.sidechain) card.sidechain->setVisible(false);
        if (sample) sample->setCardPresentation(false);
        for (auto &list : card.selectors)
            for (auto &button : list) button->setVisible(false);
        for (auto &control : controls) {
            control->setCardControl(nullptr);
            if (!folded && data && card.profile->enabled) {
                const auto declaration = std::find_if(data->declarations().begin(), data->declarations().end(),
                    [&](const auto &item) { return item.id == control->parameter; });
                const bool writable = declaration != data->declarations().end() && declaration->modifiable;
                control->setEnabled(writable && card.profile->enabled(control->parameter, *data, card.selection));
            }
        }
        card.graph = card.decoration = card.meter = {};
        return false;
    }
    if (sample && data->uid == "org.adidaw.builtin.sampler") card.selection.index[2] = sample->slot - 1;
    const auto body = juce::Rectangle<int>{0, kTitleHeight, authoredWidth(*view, getHeight()), getHeight() - kTitleHeight};
    const bool filterSidechain = card.profile == &builtin_card::autoFilter && card.selection.index[0] == 1;
    if (card.profile == &builtin_card::multibandDynamics || filterSidechain) {
        if (!card.sidechain) {
            card.sidechain = std::make_unique<CardButton>();
            card.sidechain->setTitle("Sidechain Input");
            card.sidechain->onClick = [this] {
                if (!builtinCard_ || !beginInteraction(Interaction::Menu)) return;
                auto safe = SafePointer<DevicePanelView>(this);
                const auto epoch = menuEpoch_;
                sidechainMenu().showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(builtinCard_->sidechain.get()),
                    [safe, epoch](int) {
                        if (safe && safe->menuEpoch_ == epoch) safe->endInteraction(Interaction::Menu);
                    });
            };
            addChildComponent(*card.sidechain);
        }
        juce::String source = "Audio From";
        const bool external = builtin_card::value(*data, filterSidechain ? "33" : "35") >= .5;
        const bool routing = strip.keyChoices && strip.setKey && external;
        if (routing)
            for (const auto &choice : strip.keyChoices(*data))
                if (choice.current && choice.source) source = juce::String::fromUTF8(choice.name.c_str());
        card.sidechain->setButtonText(source);
        card.sidechain->setVisible(true);
        card.sidechain->setEnabled(routing);
        card.sidechain->setBounds(place(body, filterSidechain ? builtin_card::filter_card::source
                                                              : builtin_card::dynamics_card::source));
    } else if (card.sidechain) {
        card.sidechain->setVisible(false);
    }
    card.graph = place(body, view->graph);
    card.decoration = place(body, view->decoration);
    card.meter = place(body, view->meter);
    if (sample && view->sample.w > 0 && view->sample.h > 0) {
        const auto sampleBounds = place(body, view->sample);
        sample->setBounds(sampleBounds);
        if (data->uid == "org.adidaw.builtin.oneshot") {
            const bool classic = builtin_card::value(*data, "1") < .25;
            sample->cardTrimGesture = [this](const std::string &parameter, engine::ParamEventKind kind, double normalized) {
                return editFunctionParameter(parameter, kind, normalized);
            };
            sample->setCardPresentation(sampleBounds.getHeight() < 80, SampleTile::CardPlayback{
                builtin_card::value(*data, "2"), builtin_card::value(*data, "3", 1.),
                classic ? .0001 + .9999 * builtin_card::value(*data, "4", 1.) : 1.,
                .0001 + .9999 * builtin_card::value(*data, "6", 1.), classic && builtin_card::value(*data, "5") >= .5});
        } else {
            sample->setCardPresentation(data->uid == "org.adidaw.builtin.sampler");
        }
    }
    placeColorCabControls(place(body, builtin_card::color_cab_card::sizeButtons),
                          place(body, builtin_card::color_cab_card::designControls),
                          place(body, builtin_card::color_cab_card::buildStatus));
    for (std::size_t selectorIndex = 0; selectorIndex < card.selectors.size(); ++selectorIndex) {
        auto &buttons = card.selectors[selectorIndex];
        const auto spec = std::find_if(view->selectors.begin(), view->selectors.end(), [selectorIndex](const auto &item) {
            return item.index >= 0 && static_cast<std::size_t>(item.index) == selectorIndex;
        });
        const auto labels = spec == view->selectors.end() ? std::span<const std::string_view>{}
            : spec->resolveLabels ? spec->resolveLabels(*data, card.selection) : spec->labels;
        while (buttons.size() < labels.size()) {
            const auto itemIndex = buttons.size();
            auto option = std::make_unique<CardButton>();
            option->onClick = [this, selectorIndex, itemIndex] {
                if (!builtinCard_) return;
                builtinCard_->selection.index[selectorIndex] = static_cast<int>(itemIndex);
                resized();
                repaint();
            };
            addChildComponent(*option);
            buttons.push_back(std::move(option));
        }
        for (std::size_t itemIndex = 0; itemIndex < buttons.size(); ++itemIndex) {
            auto &option = *buttons[itemIndex];
            option.setVisible(itemIndex < labels.size());
            if (itemIndex >= labels.size()) continue;
            const auto caption = cardString(labels[itemIndex]);
            option.tint = spec->colour ? juce::Colour(spec->colour) : cardOrange;
            if (option.getButtonText() != caption) {
                option.setButtonText(caption);
                option.setTitle(caption);
            }
            option.setToggleState(card.selection.index[selectorIndex] == static_cast<int>(itemIndex), juce::dontSendNotification);
            const auto area = place(body, spec->area);
            const auto count = static_cast<int>(labels.size());
            const auto offset = static_cast<int>(itemIndex);
            const auto start = area.getWidth() * offset / count, finish = area.getWidth() * (offset + 1) / count;
            option.setBounds(area.getX() + start, area.getY(), finish - start, area.getHeight());
        }
    }

    const bool showRemainder = !view->complete && (card.opened || !expands(*card.profile));
    const int rows = std::max(1, (getHeight() - kTitleHeight - 4) / ParameterControl::kHeight);
    int remaining = 0;
    for (auto &control : controls) {
        const auto layout = std::find_if(view->controls.begin(), view->controls.end(), [&](const auto &slot) {
            return slotParameter(*card.profile, slot, *data, card.selection) == control->parameter;
        });
        const auto declaration = std::find_if(data->declarations().begin(), data->declarations().end(), [&](const auto &item) {
            return item.id == control->parameter;
        });
        const bool writable = declaration != data->declarations().end() && declaration->modifiable;
        if (layout == view->controls.end()) {
            control->setCardControl(nullptr);
            control->setVisible(showRemainder);
            const bool active = !card.profile->enabled || card.profile->enabled(control->parameter, *data, card.selection);
            control->setEnabled(writable && active);
            if (showRemainder) {
                control->setBounds(body.getRight() + (remaining / rows) * ParameterControl::kWidth,
                    kTitleHeight + 2 + (remaining % rows) * ParameterControl::kHeight,
                    ParameterControl::kWidth - 3, ParameterControl::kHeight);
                ++remaining;
            }
            continue;
        }
        const bool active = !card.profile->enabled || card.profile->enabled(layout->id, *data, card.selection);
        control->setEnabled(writable && active);
        control->setVisible(true);
        control->setBounds(place(body, layout->area));
        std::function<void()> choose;
        if (layout->select >= 0) choose = [this, index = layout->select] {
            if (!builtinCard_ || builtinCard_->selection.index[0] == index) return;
            builtinCard_->selection.index[0] = index;
            resized();
            repaint();
        };
        control->setCardControl(&*layout, card.profile->tint ? card.profile->tint(layout->id, *data, card.selection) : 0,
            card.profile->sliderText ? card.profile->sliderText(layout->id, *data, card.selection) : juce::String(),
            std::move(choose));
    }
    return true;
}
namespace {
juce::Point<float> graphPoint(juce::Rectangle<float> graph, float x, float y) noexcept {
    return {graph.getX() + x * graph.getWidth(), graph.getBottom() - y * graph.getHeight()};
}
void paintSignal(juce::Graphics &graphics, juce::Rectangle<float> graph, const SharedAnalysis::Result &reading,
                 builtin_card::Signal type) {
    juce::Path contour;
    if (type == builtin_card::Signal::Waveform && reading.scopeLeft.size() > 1) {
        const auto &source = reading.scopeLeft;
        for (std::size_t i = 0; i < 128; ++i) {
            const auto offset = i * (source.size() - 1) / 127;
            const auto point = graphPoint(graph, static_cast<float>(i) / 127.f, .5f + .48f * std::clamp(source[offset], -1.f, 1.f));
            if (i == 0) contour.startNewSubPath(point); else contour.lineTo(point);
        }
        graphics.setColour(cardBlue.withAlpha(.55f));
        graphics.strokePath(contour, juce::PathStrokeType(1.f));
    } else if (type == builtin_card::Signal::Spectrum && reading.binsDbfs.size() > 1) {
        contour.startNewSubPath(graph.getBottomLeft());
        for (std::size_t i = 0; i < 160; ++i) {
            const auto fraction = static_cast<float>(i) / 159.f;
            const auto frequency = 20. * std::pow(1000., static_cast<double>(fraction));
            const auto bin = static_cast<std::size_t>(std::max(0., std::round(frequency * reading.request.fftSize /
                                                                               std::max(1., reading.sampleRate))));
            if (bin >= reading.binsDbfs.size()) break;
            const auto magnitude = std::clamp((reading.binsDbfs[bin] + 84.f) / 90.f, 0.f, 1.f);
            contour.lineTo(graphPoint(graph, fraction, magnitude));
        }
        contour.lineTo(graph.getBottomRight());
        contour.closeSubPath();
        graphics.setColour(cardBlue.withAlpha(.20f));
        graphics.fillPath(contour);
    }
}
void paintCurve(juce::Graphics &graphics, juce::Rectangle<float> graph, std::span<const float> values, juce::Colour tint) {
    juce::Path curve;
    bool start = true;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (!std::isfinite(values[i])) { start = true; continue; }
        const auto point = graphPoint(graph, static_cast<float>(i) / static_cast<float>(values.size() - 1),
                                      std::clamp(values[i], 0.f, 1.f));
        if (start) curve.startNewSubPath(point); else curve.lineTo(point);
        start = false;
    }
    if (curve.isEmpty()) return;
    auto fill = curve;
    fill.lineTo(graph.getBottomRight());
    fill.lineTo(graph.getBottomLeft());
    fill.closeSubPath();
    graphics.setGradientFill(juce::ColourGradient(tint.withAlpha(.30f), graph.getTopLeft(),
                                                  tint.withAlpha(.025f), graph.getBottomLeft(), false));
    graphics.fillPath(fill);
    graphics.setColour(tint.withAlpha(.22f));
    graphics.strokePath(curve, juce::PathStrokeType(4.f, juce::PathStrokeType::curved));
    graphics.setColour(tint);
    graphics.strokePath(curve, juce::PathStrokeType(1.5f, juce::PathStrokeType::curved));
}
} // namespace

std::optional<juce::Colour> DevicePanelView::paintFoldedBuiltinCard(juce::Graphics &graphics) {
    if (!builtinCardView() || !data || !strip.folded(id)) return std::nullopt;
    const auto bounds = getLocalBounds().toFloat().reduced(.5f);
    graphics.setGradientFill(juce::ColourGradient(cardTop, bounds.getTopLeft(), cardBottom, bounds.getBottomLeft(), false));
    graphics.fillRoundedRectangle(bounds, 6.f);
    graphics.setColour((strip.ownsPanel(this) && strip.selectionActsOn(id)) || hasKeyboardFocus(true) ? cardBorder.brighter(.35f) : cardBorder);
    graphics.drawRoundedRectangle(bounds, 6.f, 1.f);
    return cardInk;
}
bool DevicePanelView::paintBuiltinCard(juce::Graphics &graphics) {
    if (!builtinCardView() || !data || strip.folded(id)) return false;
    const auto &card = *builtinCard_;
    const auto bounds = getLocalBounds().toFloat().reduced(.5f);
    graphics.setGradientFill(juce::ColourGradient(cardTop, bounds.getTopLeft(), cardBottom, bounds.getBottomLeft(), false));
    graphics.fillRoundedRectangle(bounds, 6.f);
    const auto titleBounds = bounds.withHeight(static_cast<float>(kTitleHeight));
    graphics.setGradientFill(juce::ColourGradient(juce::Colour(0xff3a3c43), titleBounds.getTopLeft(),
                                                  juce::Colour(0xff27282d), titleBounds.getBottomLeft(), false));
    graphics.fillRoundedRectangle(titleBounds, 4.f);
    graphics.setColour((strip.ownsPanel(this) && strip.selectionActsOn(id)) || hasKeyboardFocus(true) ? cardBorder.brighter(.35f) : cardBorder);
    graphics.drawRoundedRectangle(bounds, 6.f, 1.f);
    const auto power = enabled.getBounds().toFloat().getCentre();
    juce::Path switchRing;
    switchRing.addCentredArc(power.x, power.y, 4.5f, 4.5f, 0.f, .55f, juce::MathConstants<float>::twoPi - .55f, true);
    graphics.setColour(enabled.getToggleState() ? cardOrange : cardDim);
    graphics.strokePath(switchRing, juce::PathStrokeType(1.3f));
    graphics.drawVerticalLine(juce::roundToInt(power.x), power.y - 5.5f, power.y - .6f);
    if (!card.graph.isEmpty()) {
        const auto graph = card.graph.toFloat();
        graphics.setColour(cardWell);
        graphics.fillRoundedRectangle(graph, 4.f);
        juce::Graphics::ScopedSaveState state(graphics);
        graphics.reduceClipRegion(card.graph.reduced(1));
        graphics.setColour(cardBorder.withAlpha(.4f));
        for (int i = 1; i < 8; ++i)
            graphics.drawVerticalLine(juce::roundToInt(graph.getX() + graph.getWidth() * static_cast<float>(i) / 8.f),
                                      graph.getY(), graph.getBottom());
        for (int i = 1; i < 5; ++i)
            graphics.drawHorizontalLine(juce::roundToInt(graph.getY() + graph.getHeight() * static_cast<float>(i) / 5.f),
                                        graph.getX(), graph.getRight());
        if (card.reading) paintSignal(graphics, graph, *card.reading, card.profile->signal);
        std::array<float, 161> values{};
        const auto render = [&](builtin_card::Curve function, juce::Colour tint) {
            for (std::size_t i = 0; i < values.size(); ++i)
                values[i] = static_cast<float>(function(*data, card.selection, static_cast<double>(i) / 160.));
            paintCurve(graphics, graph, values, tint);
        };
        const auto curveTint = card.profile->curveTint ? juce::Colour(card.profile->curveTint) : cardOrange;
        if (card.profile->curveSamples) {
            const auto snapshot = strip.root.current();
            card.profile->curveSamples(*data, card.selection, snapshot ? snapshot->sampleRate : 48000., values);
            paintCurve(graphics, graph, values, curveTint);
        } else if (card.profile->snapshotCurve) {
            const auto snapshot = strip.root.current();
            if (card.profile->snapshotCurve(*data, snapshot.get(), values)) paintCurve(graphics, graph, values, curveTint);
        } else if (card.profile->curve) render(card.profile->curve, curveTint);
        if (card.profile->secondCurve) render(card.profile->secondCurve, cardBlue);
        if (card.profile == &builtin_card::reverb) builtin_card::reverb_card::paint(graphics, graph, *data);
        if (card.profile == &builtin_card::vocoder) {
            builtin_card::paintVocoderBands(graphics, graph, *data, card.reading != nullptr);
        } else if (card.profile->handles) {
            std::array<Handle, 40> handles{};
            const auto count = std::min(handles.size(), card.profile->handles(*data, card.selection, handles));
            for (std::size_t index = 0; index < count; ++index) {
                const auto &handle = handles[index];
                const auto tint = handle.colour ? juce::Colour(handle.colour) : cardOrange;
                const bool selected = handle.select >= 0 && handle.select == card.selection.index[0];
                const auto diameter = handle.label.empty() ? selected ? 9.f : 7.f : selected ? 17.f : 13.f;
                const auto marker = graph.reduced(diameter * .5f + 1.f).getConstrainedPoint(graphPoint(graph, handle.x, handle.y));
                const juce::Rectangle<float> circle{marker.x - diameter * .5f, marker.y - diameter * .5f, diameter, diameter};
                graphics.setColour(tint.withAlpha(.24f));
                graphics.fillEllipse(circle.expanded(2.f));
                graphics.setColour(tint);
                graphics.fillEllipse(circle);
                graphics.setColour(cardWell);
                if (handle.label.empty()) graphics.fillEllipse(circle.reduced(diameter * .30f));
                else {
                    graphics.setFont(look::font(9.f, true));
                    graphics.drawText(cardString(handle.label), circle, juce::Justification::centred);
                }
            }
        }
    }
    if (!card.meter.isEmpty()) {
        const auto pair = card.meter.toFloat();
        const auto channelWidth = std::clamp((pair.getWidth() - 2.f) * .5f, 2.f, 5.f);
        for (std::size_t channel = 0; channel < 2; ++channel) {
            const auto well = pair.withX(pair.getCentreX() + (channel == 0 ? -channelWidth - 1.f : 1.f)).withWidth(channelWidth);
            graphics.setColour(juce::Colour(0xff0d0e10));
            graphics.fillRoundedRectangle(well, 1.2f);
            if (card.reading) {
                const auto decibels = 20.f * std::log10(std::max(1.e-6f, card.reading->peak[channel]));
                const auto height = well.getHeight() * std::clamp((decibels + 60.f) / 60.f, 0.f, 1.f);
                const auto fill = well.withTop(well.getBottom() - height);
                graphics.setGradientFill(juce::ColourGradient(juce::Colour(0xffff6b43), well.getTopLeft(),
                                                               juce::Colour(0xff56c560), well.getBottomLeft(), false));
                graphics.fillRoundedRectangle(fill, 1.2f);
            }
        }
    }
    if (card.profile->decorate && !card.decoration.isEmpty()) {
        const auto snapshot = strip.root.current();
        auto selection = card.selection;
        if (card.profile == &builtin_card::multibandDynamics) selection.index[2] = card.reading ? 1 : 0;
        if (sample && data->uid == "org.adidaw.builtin.sampler") selection.index[2] = sample->slot - 1;
        card.profile->decorate(graphics, card.decoration.toFloat(), *data, selection, snapshot.get());
    }
    return true;
}
void DevicePanelView::frameBuiltinCard(const std::shared_ptr<SharedAnalysis> &service) {
    if (!builtinCard_) return;
    auto &card = *builtinCard_;
    if (!service || !builtinCardView() || !data || !data->available || !isShowing() || strip.folded(id)) {
        if (card.reading) { card.reading.reset(); repaint(); }
        card.analysis = {};
        card.broker.reset();
        return;
    }
    if (card.broker.lock() != service) {
        card.analysis = {};
        card.reading.reset();
        card.broker = service;
    }
    if (!card.analysis) {
        SharedAnalysis::Request request{data->track, engine::ScopePoint::DeviceOutput};
        request.device = id;
        request.channel = SharedAnalysis::Channel::StereoPower;
        request.outputs = SharedAnalysis::Meters;
        if (card.profile->signal == builtin_card::Signal::Spectrum) request.outputs |= SharedAnalysis::Spectrum;
        if (card.profile->signal == builtin_card::Signal::Waveform) request.outputs |= SharedAnalysis::Scope;
        try { card.analysis = service->acquire(request); } catch (...) { return; }
        card.first = card.analysis.sourcePosition();
    }
    auto reading = card.analysis.read();
    const auto now = strip.root.input.ms();
    if (reading && reading->generation != card.first.generation) card.first = {reading->generation, 0};
    if (reading && reading->firstSequence + reading->request.fftSize <= card.first.written) reading.reset();
    if (reading && reading->advancing && reading->firstStamp + reading->request.fftSize >
               strip.root.renderedSamplePosition()) reading = card.reading;
    if (reading && reading != card.reading) card.updateMs = now;
    if (now - card.updateMs > 250) reading.reset();
    if (reading == card.reading) return;
    card.reading = std::move(reading);
    if (card.profile == &builtin_card::multibandDynamics) repaint(card.decoration);
    else repaint(card.graph.getUnion(card.meter));
}
bool DevicePanelView::pressBuiltinGraph(juce::Point<float> point) {
    if (!builtinCardView() || !data || !validTarget() || !builtinCard_->profile->handles ||
        !builtinCard_->graph.toFloat().expanded(5.f).contains(point)) return false;
    const SafePointer<DevicePanelView> safe(this);
    auto &card = *builtinCard_;
    std::array<Handle, 40> handles{};
    const auto count = std::min(handles.size(), card.profile->handles(*data, card.selection, handles));
    float distance = 13.f;
    const Handle *hit = nullptr;
    for (std::size_t index = 0; index < count; ++index) {
        const auto &handle = handles[index];
        const float candidate = point.getDistanceFrom(graphPoint(card.graph.toFloat(), handle.x, handle.y));
        if (candidate < distance) { distance = candidate; hit = &handle; }
    }
    if (!hit) return false;
    if (hit->select >= 0) {
        card.selection.index[0] = hit->select;
        resized();
        repaint();
    }
    BuiltinCard::Drag drag{*hit, *data, {}, {}, {}, 0., point.y, builtin_card::value(*data, hit->yParameter), point};
    if (!hit->xParameter.empty() && !hit->yParameter.empty() && strip.guardedPairGesture) {
        drag.pair.emplace(engine::ParameterPair{{{std::string(hit->xParameter), builtin_card::value(*data, hit->xParameter)},
                                                {std::string(hit->yParameter), builtin_card::value(*data, hit->yParameter)}}});
        if (!strip.editPairExpected(drag.target, *drag.pair, engine::ParameterPairEvent::Begin, drag.owner) || !safe)
            return true;
        strip.root.followDeviceAutomation(id, (*drag.pair)[0].first);
    } else {
        drag.single = std::string(hit->xParameter.empty() ? hit->yParameter : hit->xParameter);
        if (drag.single.empty()) return true; // selection-only handle
        drag.last = builtin_card::value(*data, drag.single);
        if (!strip.editExpected(drag.target, drag.single, engine::ParamEventKind::Begin, drag.last) || !safe) return true;
        strip.root.followDeviceAutomation(id, drag.single);
    }
    if (safe && builtinCard_) builtinCard_->drag = std::move(drag);
    return true;
}
bool DevicePanelView::dragBuiltinGraph(juce::Point<float> point) {
    if (!builtinCard_ || !builtinCard_->drag) return false;
    const SafePointer<DevicePanelView> safe(this);
    auto &card = *builtinCard_;
    auto &drag = *card.drag;
    const auto graph = card.graph.toFloat();
    if (!data || graph.isEmpty() || presentedInstance() != drag.target.instance || !validTarget()) {
        endBuiltinGraph(true);
        return true;
    }
    const auto parameterValue = [&](std::string_view parameter) {
        if (drag.handle.relativeY && parameter == drag.handle.yParameter)
            return std::clamp(drag.initialY + (drag.pressY - point.y) / graph.getHeight(), 0., 1.);
        const auto coordinate = parameter == drag.handle.xParameter
            ? (point.x - graph.getX()) / graph.getWidth() : (graph.getBottom() - point.y) / graph.getHeight();
        const auto normalized = static_cast<double>(std::clamp(coordinate, 0.f, 1.f));
        return std::clamp(card.profile->dragValue ? card.profile->dragValue(parameter, *data, card.selection, normalized)
                                                  : normalized, 0., 1.);
    };
    drag.lastPoint = point;
    bool accepted = false;
    if (drag.pair) {
        for (auto &[parameter, amount] : *drag.pair) amount = parameterValue(parameter);
        accepted = strip.editPairExpected(drag.target, *drag.pair, engine::ParameterPairEvent::Value, drag.owner);
    } else {
        drag.last = parameterValue(drag.single);
        accepted = strip.editExpected(drag.target, drag.single, engine::ParamEventKind::Value, drag.last);
    }
    if (safe && !accepted) endBuiltinGraph(true);
    return true;
}
void DevicePanelView::releaseBuiltinGraph(juce::Point<float> point) {
    if (!builtinCard_ || !builtinCard_->drag) return;
    const SafePointer<DevicePanelView> safe(this);
    if (point != builtinCard_->drag->lastPoint) {
        dragBuiltinGraph(point);
        if (!safe) return;
    }
    endBuiltinGraph();
}
bool DevicePanelView::endBuiltinGraph(bool cancel) {
    if (!builtinCard_ || !builtinCard_->drag) return false;
    auto drag = std::move(*builtinCard_->drag);
    builtinCard_->drag.reset();
    if (drag.pair) {
        strip.editPairExpected(drag.target, *drag.pair,
            cancel ? engine::ParameterPairEvent::Cancel : engine::ParameterPairEvent::End, drag.owner);
    } else {
        strip.editExpected(drag.target, drag.single,
                           cancel ? engine::ParamEventKind::Cancel : engine::ParamEventKind::End, drag.last);
    }
    return true;
}
} // namespace adi::ui
