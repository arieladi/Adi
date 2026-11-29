// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_palette.hpp"

#include "ui_look.hpp"
#include "ui_shell.hpp"

#include <algorithm>
#include <string_view>
#include <utility>

namespace adi::ui {
namespace {

constexpr int kMargin = 10, kModeWidth = 54, kResultInset = 6;

void stroke(juce::Graphics &g, const juce::Path &path) {
    g.strokePath(path, juce::PathStrokeType(1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

void glyph(juce::Graphics &g, FloatingSearch::Mode mode, juce::Point<float> centre) {
    using Mode = FloatingSearch::Mode;
    juce::Path path;
    switch (mode) {
    case Mode::Samples:
        path.startNewSubPath(-9.f, 0.f);
        path.lineTo(-6.f, 0.f);
        path.lineTo(-3.f, -5.f);
        path.lineTo(1.f, 5.f);
        path.lineTo(4.f, -3.f);
        path.lineTo(7.f, 0.f);
        path.lineTo(10.f, 0.f);
        break;
    case Mode::Devices:
        path.addRoundedRectangle(-4.f, -5.f, 9.f, 10.f, 1.6f);
        path.startNewSubPath(-8.f, 0.f);
        path.lineTo(-4.f, 0.f);
        path.startNewSubPath(5.f, -2.f);
        path.lineTo(8.f, -2.f);
        path.startNewSubPath(5.f, 2.f);
        path.lineTo(8.f, 2.f);
        break;
    case Mode::AI:
        path.startNewSubPath(0.f, -9.f);
        path.quadraticTo(2.f, -2.f, 9.f, 0.f);
        path.quadraticTo(2.f, 2.f, 0.f, 9.f);
        path.quadraticTo(-2.f, 2.f, -9.f, 0.f);
        path.quadraticTo(-2.f, -2.f, 0.f, -9.f);
        path.closeSubPath();
        path.applyTransform(juce::AffineTransform::translation(centre.x, centre.y));
        g.fillPath(path);
        return;
    case Mode::Commands:
        path.startNewSubPath(-7.f, -4.f);
        path.lineTo(-2.f, 0.f);
        path.lineTo(-7.f, 4.f);
        path.startNewSubPath(1.f, 4.f);
        path.lineTo(8.f, 4.f);
        break;
    }
    path.applyTransform(juce::AffineTransform::translation(centre.x, centre.y));
    stroke(g, path);
}

} // namespace

FloatingSearch::ModeButton::ModeButton(Mode type, const juce::String &label) : juce::Button(label), mode(type) {
    setMouseClickGrabsKeyboardFocus(false);
    setWantsKeyboardFocus(false);
}

void FloatingSearch::ModeButton::paintButton(juce::Graphics &g, bool over, bool down) {
    const bool active = getToggleState();
    const auto ring = juce::Rectangle<float>(42.f, 42.f)
                          .withCentre({static_cast<float>(getWidth()) * 0.5f, 22.f});
    g.setColour(active ? look::accent : over || down ? look::outline : look::field);
    g.fillEllipse(ring);
    if (!active) {
        g.setColour(look::outline);
        g.drawEllipse(ring, 1.f);
    }
    g.setColour(active ? look::ink : look::text);
    glyph(g, mode, ring.getCentre());
    g.setColour(active ? look::text : look::textDim);
    g.setFont(look::font(look::fontBody).withHeight(11.f));
    g.drawText(getButtonText(), getLocalBounds().withTrimmedTop(44), juce::Justification::centred);
}

FloatingSearch::FloatingSearch(AdiRootComponent &root) : root_(root) {
    setVisible(false);
    setSize(kWidth, kHeader);
    addAndMakeVisible(field_);
    field_.setFont(look::font(look::fontBody).withHeight(16.f));
    field_.setColour(juce::TextEditor::backgroundColourId, juce::Colours::transparentBlack);
    field_.setColour(juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    field_.setColour(juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);
    field_.setIndents(4, 1);
    field_.intercept = [this](const juce::KeyPress &key) { return keyPressed(key); };
    field_.onTextChange = [this] { refreshQuery(); };
    for (auto &button : modes_) {
        addChildComponent(button);
        button.setVisible(button.mode != Mode::AI);
        button.onClick = [this, mode = button.mode] { (void)chooseMode(mode); };
    }
    addChildComponent(previewToggle_);
    previewToggle_.setMouseClickGrabsKeyboardFocus(false);
    previewToggle_.setWantsKeyboardFocus(false);
    previewToggle_.onClick = [this] {
        root_.command(AppCommands::ToggleBrowserPreview);
        const auto enabled = root_.commands().browserPreviewEnabled();
        previewToggle_.setToggleState(enabled, juce::dontSendNotification);
        if (enabled && !previewPath_.empty() && root_.playSamplePreview)
            root_.playSamplePreview(previewPath_, 0.);
    };
    refill();
}

void FloatingSearch::open() {
    open_ = true;
    if (!chooseMode(Mode::Samples))
        refill();
    setVisible(true);
    toFront(false);
    if (isShowing())
        field_.grabKeyboardFocus();
}

void FloatingSearch::dismiss() {
    if (!open_)
        return;
    open_ = false;
    const auto *focus = getCurrentlyFocusedComponent();
    const bool heldFocus = !focus || focus == this || isParentOf(focus);
    stopPreview();
    setVisible(false);
    if (auto done = onDismiss)
        done(heldFocus);
}

void FloatingSearch::setAgentAvailable(bool available) {
    if (std::exchange(agentAvailable_, available) == available)
        return;
    if (!available && mode_ == Mode::AI)
        (void)chooseMode(Mode::Samples);
    resized();
    repaint();
}

bool FloatingSearch::chooseMode(Mode mode) {
    if (mode == mode_ || (mode == Mode::AI && !agentAvailable_))
        return false;
    drafts_[static_cast<std::size_t>(mode_)] = field_.getText();
    mode_ = mode;
    field_.setText(drafts_[static_cast<std::size_t>(mode_)], false);
    if (mode_ == Mode::Devices && root_.browser.pluginScan().phase == PluginScan::Phase::NotStarted &&
        root_.browser.scanPlugins)
        root_.browser.scanPlugins();
    refill();
    if (isShowing())
        field_.grabKeyboardFocus();
    return true;
}

void FloatingSearch::setQuery(juce::String text) {
    field_.setText(text, false);
    refreshQuery();
}

void FloatingSearch::refreshSources() {
    if (open_ && (mode_ == Mode::Samples || mode_ == Mode::Devices))
        refill();
}

void FloatingSearch::refreshQuery() {
    auto &draft = drafts_[static_cast<std::size_t>(mode_)];
    auto text = field_.getText();
    if (draft != text) {
        draft = std::move(text);
        refill();
    }
}

void FloatingSearch::refill() {
    static constexpr std::array hints{"Search samples", "Search devices, plug-ins and presets",
                                      "Ask the agent", "Find a command"};
    field_.setTextToShowWhenEmpty(hints[static_cast<std::size_t>(mode_)], look::textFaint);
    for (auto &button : modes_)
        button.setToggleState(button.mode == mode_, juce::dontSendNotification);
    libraryRows_.clear();
    commandRows_.clear();
    switch (mode_) {
    case Mode::Samples:
    case Mode::Devices: {
        const auto kind = mode_ == Mode::Samples ? BrowserPanel::SearchKind::Samples : BrowserPanel::SearchKind::Devices;
        libraryRows_ = root_.browser.searchItems(field_.getText().toStdString(), kind, kLibraryResults);
        break;
    }
    case Mode::AI:
        break;
    case Mode::Commands: {
        auto &commands = root_.commands();
        juce::Array<juce::CommandID> ids;
        commands.getAllCommands(ids);
        const auto *mappings = commands.manager.getKeyMappings();
        const auto needle = fuzzy::utf32(field_.getText().toStdString());
        for (const auto id : ids) {
            if (id == AppCommands::CommandPalette)
                continue;
            juce::ApplicationCommandInfo info(id);
            commands.getCommandInfo(id, info);
            auto label = info.shortName.toStdString();
            if (label.empty() || (!needle.empty() && !fuzzy::hasMatch(needle, fuzzy::utf32(label))))
                continue;
            const bool enabled = (info.flags & juce::ApplicationCommandInfo::isDisabled) == 0;
            CommandRow row{id, std::move(label), {}, enabled, 0, {}};
            if (!needle.empty())
                row.score = fuzzy::match(needle, fuzzy::utf32(row.label), &row.marked);
            if (const auto keys = mappings->getKeyPressesAssignedToCommand(id); !keys.isEmpty())
                row.hint = keys[0].getTextDescriptionWithIcons().toStdString();
            commandRows_.push_back(std::move(row));
        }
        if (!needle.empty()) {
            std::ranges::stable_sort(commandRows_, std::greater<>{}, &CommandRow::score);
        }
        break;
    }
    }
    selected_ = rowCount() ? 0 : -1;
    if (open_ && mode_ == Mode::Samples && selected_ >= 0 && field_.getText().isNotEmpty())
        selectPreview();
    else
        stopPreview();
    const bool preview = mode_ == Mode::Samples && !libraryRows_.empty();
    previewToggle_.setVisible(preview);
    previewToggle_.setToggleState(root_.commands().browserPreviewEnabled(), juce::dontSendNotification);
    const int rows = mode_ == Mode::AI ? 1 : std::max(1, std::min(kRows, rowCount()));
    setSize(getWidth(), kHeader + 2 * kResultInset + rows * kRow + (preview ? kFooter : 0) + kMargin);
    resized();
    repaint();
}

int FloatingSearch::rowCount() const noexcept {
    return static_cast<int>(mode_ == Mode::Commands ? commandRows_.size() : libraryRows_.size());
}

int FloatingSearch::firstRow() const noexcept {
    return std::clamp(selected_ - kRows + 1, 0, std::max(0, rowCount() - kRows));
}

void FloatingSearch::select(int row, bool preview) {
    if (rowCount() == 0)
        return;
    selected_ = std::clamp(row, 0, rowCount() - 1);
    if (preview)
        selectPreview();
    repaint();
}

void FloatingSearch::selectPreview() {
    if (mode_ != Mode::Samples || selected_ < 0)
        return;
    const auto &path = std::get<LibraryFile>(libraryRows_[static_cast<std::size_t>(selected_)].value).path;
    if (path == previewPath_)
        return;
    previewPath_ = path;
    if (root_.selectSamplePreview)
        root_.selectSamplePreview(path);
    if (root_.commands().browserPreviewEnabled() && root_.playSamplePreview)
        root_.playSamplePreview(path, 0.);
}

void FloatingSearch::stopPreview() {
    if (previewPath_.empty())
        return;
    previewPath_.clear();
    if (root_.selectSamplePreview)
        root_.selectSamplePreview({});
    else if (root_.stopSamplePreview)
        root_.stopSamplePreview();
}

void FloatingSearch::activate() {
    if (mode_ == Mode::AI) {
        const auto draft = field_.getText();
        auto question = draft.trim().toStdString();
        auto submit = onSubmitAgent;
        if (!agentAvailable_ || question.empty() || !submit)
            return;
        const juce::Component::SafePointer<FloatingSearch> alive(this);
        if (submit(std::move(question)) && alive) {
            if (mode_ == Mode::AI && field_.getText() == draft)
                setQuery({});
            dismiss();
        }
        return;
    }
    if (selected_ < 0)
        return;
    const auto row = static_cast<std::size_t>(selected_);
    juce::Component::SafePointer<AdiRootComponent> root(&root_);
    if (mode_ == Mode::Commands) {
        const auto command = commandRows_[row];
        dismiss();
        if (root != nullptr) {
            if (command.enabled)
                root->command(command.id);
            else
                root->say(command.label + " is unavailable now.");
        }
    } else {
        const auto item = libraryRows_[row];
        dismiss();
        if (root != nullptr)
            root->browser.loadSearchItem(item);
    }
}

void FloatingSearch::moveMode(int direction) {
    for (int next = static_cast<int>(mode_) + direction; next >= 0 && next < static_cast<int>(modes_.size());
         next += direction) {
        if (chooseMode(static_cast<Mode>(next)))
            return;
    }
}

bool FloatingSearch::keyPressed(const juce::KeyPress &key) {
    if (!open_)
        return false;
    refreshQuery();
    const auto mods = key.getModifiers();
    if (mode_ == Mode::Samples && selected_ >= 0 && root_.playSamplePreview &&
        key.isKeyCode(juce::KeyPress::returnKey) && mods.withoutMouseButtons() == juce::ModifierKeys::shiftModifier) {
        selectPreview();
        root_.playSamplePreview(previewPath_, 0.);
        return true;
    }
    if (mods.isAnyModifierKeyDown())
        return false;
    if (key.isKeyCode(juce::KeyPress::leftKey) || key.isKeyCode(juce::KeyPress::rightKey))
        moveMode(key.isKeyCode(juce::KeyPress::leftKey) ? -1 : 1);
    else if (key.isKeyCode(juce::KeyPress::upKey) || key.isKeyCode(juce::KeyPress::downKey))
        select(selected_ + (key.isKeyCode(juce::KeyPress::upKey) ? -1 : 1), true);
    else if (key.isKeyCode(juce::KeyPress::returnKey))
        activate();
    else if (key.isKeyCode(juce::KeyPress::escapeKey))
        dismiss();
    else
        return false;
    return true;
}

juce::Rectangle<int> FloatingSearch::resultArea() const noexcept {
    return {kMargin, kHeader, field_.getRight() - kMargin + 8, getHeight() - kHeader - kMargin};
}

void FloatingSearch::resized() {
    const int count = agentAvailable_ ? 4 : 3;
    const int modeStart = getWidth() - kMargin - count * kModeWidth;
    field_.setBounds(kMargin + 42, kMargin + 4, std::max(0, modeStart - kMargin - 58), kFieldHeight - 8);
    int x = modeStart;
    for (auto &button : modes_) {
        const bool visible = button.mode != Mode::AI || agentAvailable_;
        button.setVisible(visible);
        if (visible) {
            button.setBounds(x, kMargin, kModeWidth, kHeader - kMargin);
            x += kModeWidth;
        }
    }
    const auto area = resultArea();
    previewToggle_.setBounds(area.getX() + kResultInset, area.getBottom() - kFooter, 26, kFooter);
}

void FloatingSearch::paint(juce::Graphics &g) {
    const auto field = juce::Rectangle<int>(kMargin, kMargin, field_.getRight() - kMargin + 8, kFieldHeight);
    const auto well = resultArea();
    g.setColour(look::field);
    g.fillRoundedRectangle(field.toFloat(), 22.f);
    g.setColour(mode_ == Mode::AI ? look::accent : look::outline);
    g.drawRoundedRectangle(field.toFloat(), 22.f, 1.f);
    const auto centre = juce::Point<float>(static_cast<float>(field.getX() + 23), static_cast<float>(field.getCentreY()));
    if (mode_ == Mode::AI) {
        glyph(g, Mode::AI, centre);
    } else {
        g.setColour(look::textDim);
        g.drawEllipse(centre.x - 7.f, centre.y - 7.f, 12.f, 12.f, 1.7f);
        g.drawLine(centre.x + 3.f, centre.y + 3.f, centre.x + 9.f, centre.y + 9.f, 1.7f);
    }
    g.setColour(look::panel);
    g.fillRoundedRectangle(well.toFloat(), 12.f);
    g.setColour(look::outline);
    g.drawRoundedRectangle(well.toFloat(), 12.f, 1.f);
    const auto font = look::font(look::fontBody);
    g.setFont(font);
    g.setColour(look::textDim);
    if (mode_ == Mode::AI || rowCount() == 0) {
        g.drawFittedText(mode_ == Mode::AI ? "Enter sends this line to the agent." : "No matching results",
                         well.reduced(13, 0), juce::Justification::centredLeft, 1);
        return;
    }
    const int first = firstRow();
    for (int offset = 0; offset < kRows && first + offset < rowCount(); ++offset) {
        const int index = first + offset;
        const auto at = static_cast<std::size_t>(index);
        auto bounds = well.reduced(kResultInset, 0).withY(kHeader + kResultInset + offset * kRow).withHeight(kRow);
        if (index == selected_) {
            g.setColour(look::field);
            g.fillRoundedRectangle(bounds.toFloat(), 5.f);
        }
        bounds.reduce(8, 0);
        if (mode_ == Mode::Commands) {
            const auto &row = commandRows_[at];
            g.setColour(look::textDim);
            const auto hint = row.enabled ? juce::String::fromUTF8(row.hint.c_str()) : juce::String("Unavailable");
            g.drawText(hint, bounds.removeFromRight(110), juce::Justification::centredRight, true);
            juce::AttributedString label;
            const auto letters = fuzzy::utf32(row.label);
            for (std::size_t c = 0; c < letters.size(); ++c) {
                const bool marked = std::ranges::find(row.marked, c) != row.marked.end();
                label.append(juce::String::charToString(static_cast<juce::juce_wchar>(letters[c])), font,
                             row.enabled ? marked ? look::accent : look::text : look::textFaint);
            }
            label.setJustification(juce::Justification::centredLeft);
            g.saveState();
            g.reduceClipRegion(bounds);
            label.draw(g, bounds.toFloat());
            g.restoreState();
        } else {
            const auto &row = libraryRows_[at];
            if (!row.hint.empty()) {
                g.setColour(look::textDim);
                g.drawText(juce::String::fromUTF8(row.hint.c_str()), bounds.removeFromRight(130),
                           juce::Justification::centredRight, true);
            }
            g.setColour(row.unavailableReason.empty() ? look::text : look::textFaint);
            g.drawText(juce::String::fromUTF8(row.label.c_str()), bounds, juce::Justification::centredLeft, true);
        }
    }
    if (previewToggle_.isVisible()) {
        auto footer = well.reduced(kResultInset + 4, 0).withTop(well.getBottom() - kFooter);
        g.setColour(look::outline);
        g.drawHorizontalLine(footer.getY(), static_cast<float>(footer.getX()), static_cast<float>(footer.getRight()));
        g.setColour(look::textDim);
        g.drawText("Preview", footer.withTrimmedLeft(25), juce::Justification::centredLeft);
    }
}

void FloatingSearch::mouseUp(const juce::MouseEvent &event) {
    refreshQuery();
    const auto area = resultArea().reduced(kResultInset);
    if (!area.contains(event.getPosition()) || event.mods.isPopupMenu())
        return;
    const auto offset = (event.y - area.getY()) / kRow;
    const auto row = firstRow() + offset;
    if (offset < kRows && row < rowCount()) {
        select(row, false);
        activate();
    }
}

} // namespace adi::ui
