// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_settings.hpp"
#include "ui_controls.hpp"
#include "ui_look.hpp"
#include "ui_value_entry.hpp"
#include "adi/store.hpp"
#include "adi/ui/library_folder_settings.hpp"
#include "adi/ui/recording_edits.hpp"
#include "adi/ui/settings_availability.hpp"
#include <algorithm>
#include <cmath>
namespace adi::ui {
namespace {
using settings::Scope;
using settings::Type;
using settings::Value;
constexpr auto unavailable = "Not available in this build.";
// A value as the page shows it: words as they are, nothing as Live's "None", numbers
// plainly, a list one per ";".
juce::String text(const Value &v) {
    if (v.is_string())
        return v.get<std::string>().empty() ? juce::String("None") : juce::String::fromUTF8(v.get<std::string>().c_str());
    if (v.is_boolean())
        return v.get<bool>() ? "On" : "Off";
    if (v.is_number_integer())
        return juce::String(v.get<std::int64_t>());
    if (v.is_number())
        return juce::String(v.get<double>());
    if (v.is_array()) {
        juce::StringArray parts;
        for (const auto &item : v)
            parts.add(text(item));
        return parts.joinIntoString("; ");
    }
    if (v.is_object()) {
        // A table (window.zoom, N4): its rows, "name = value".
        juce::StringArray parts;
        for (const auto &[name, item] : v.items())
            parts.add(juce::String::fromUTF8(name.c_str()) + " = " + text(item));
        return parts.joinIntoString("; ");
    }
    return {};
}
bool legacyThemeChoice(const settings::Setting &setting, const Value &choice) {
    return setting.key == "lookfeel.theme" && choice == "os";
}
// SC-562 (ADR-0286 d3): Record Quantize in the Rec-Q menu's words. While 1.32 is staged no song can store
// triplets, so the four triplet choices are not offered, as in the menu, and a stored one reads as its
// straight base, the default a new track takes (d7).
const RecordQuantizeEntry *recordQuantizeEntry(const settings::Setting &setting, const Value &choice) {
    return setting.key == "record.quantize" && choice.is_string() ? findRecordQuantizeEntry(choice.get<std::string>())
                                                                  : nullptr;
}
bool stagedTripletChoice(const settings::Setting &setting, const Value &choice) {
    const auto *entry = recordQuantizeEntry(setting, choice);
    return kUserVersion < kRecordQuantizeSchemaUserVersion && entry && !entry->triplets.empty();
}
juce::String choiceLabel(const settings::Setting &setting, const Value &choice) {
    if (const auto *entry = recordQuantizeEntry(setting, choice))
        return juce::String(entry->words.data(), entry->words.size());
    const auto name = text(choice);
    if (setting.key == "record.bitDepth")
        return name + (choice == 32 ? "-bit float" : "-bit PCM");
    if (setting.key == "lookfeel.theme" || setting.key == "lookfeel.density") {
        if (name == "mixview") return "Mix View";
        if (name == "midgrey") return "Mid Grey";
        return name.substring(0, 1).toUpperCase() + name.substring(1);
    }
    return name;
}
// A list typed in the box: one entry per ";", blanks dropped.
Value list(const juce::String &typed) {
    Value out = Value::array();
    for (auto part : juce::StringArray::fromTokens(typed, ";", ""))
        if (part.trim().isNotEmpty())
            out.push_back(part.trim().toStdString());
    return out;
}
// Live's switch: a box that reads On, lit, or Off. With the focus, either arrow or Enter
// switches it, as a click does (manual 40.1.2).
class SettingSwitch final : public juce::TextButton {
  public:
    bool keyPressed(const juce::KeyPress &k) override {
        const bool key = k == juce::KeyPress::upKey || k == juce::KeyPress::downKey ||
                         k == juce::KeyPress::returnKey;
        if (!key || !isEnabled())
            return juce::TextButton::keyPressed(k);
        setToggleState(!getToggleState(), juce::dontSendNotification);
        if (onClick)
            onClick();
        return true;
    }
};
} // namespace
SettingRow::SettingRow(SettingsPanel &panel, const settings::Setting &s)
    : setting(s), panel_(panel), available_(settingAvailable(s.key)) {
    setTitle(juce::String::fromUTF8(s.label.c_str()));
    setTooltip(available_ ? juce::String::fromUTF8(s.help.c_str())
                          : juce::String(unavailable) + " " + juce::String::fromUTF8(s.help.c_str()));
    switch (s.type) {
    case Type::Bool: {
        auto button = std::make_unique<SettingSwitch>();
        button->setClickingTogglesState(true);
        button->setColour(juce::TextButton::buttonColourId, look::button);
        auto *raw = button.get();
        button->onClick = [this, raw] { commit(raw->getToggleState()); };
        control = std::move(button);
        break;
    }
    case Type::Choice: {
        auto chooser = std::make_unique<juce::ComboBox>();
        for (std::size_t i = 0; i < s.choices.size(); ++i)
            if (const auto &choice = s.choices[i]; !legacyThemeChoice(s, choice) && !stagedTripletChoice(s, choice))
                chooser->addItem(choiceLabel(s, choice), static_cast<int>(i) + 1);
        auto *raw = chooser.get();
        chooser->onChange = [this, raw] {
            const int i = raw->getSelectedId() - 1;
            if (i >= 0 && static_cast<std::size_t>(i) < setting.choices.size())
                commit(setting.choices[static_cast<std::size_t>(i)]);
        };
        control = std::move(chooser);
        break;
    }
    case Type::Int:
    case Type::Real:
        if (s.max > s.min) {
            // Live's value box: drag it, or type into it.
            auto box = std::make_unique<ValueSlider>();
            box->setSliderStyle(juce::Slider::LinearBar);
            box->setTextBoxStyle(juce::Slider::TextBoxLeft, true, 80, 20);
            setSliderRange(*box, s.min, s.max, s.type == Type::Int ? 1. : 0.);
            box->enableValueEdits(s.defaultValue.get<double>());
            box->applyInputSettings(panel.store);
            box->setTypedEntryOnClick(true);
            box->setScrollWheelEnabled(false);
            // With the focus, the arrows step it: by one, or a hundredth of its range. A click takes the
            // focus as a click (no focus ring, focusOfChildComponentChanged); the keyboard's shows it.
            box->setWantsKeyboardFocus(true);
            box->setMouseClickGrabsKeyboardFocus(true);
            box->setNumDecimalPlacesToDisplay(s.type == Type::Int ? 0 : 2);
            auto *raw = box.get();
            auto send = [this, raw] {
                if (setting.type == Type::Int)
                    commit(static_cast<std::int64_t>(std::llround(raw->getValue())));
                else
                    commit(raw->getValue());
            };
            box->onDragEnd = send;
            box->onValueChange = [raw, send] {
                if (!raw->isValueDragging() && !raw->isDiscreteEdit())
                    send();
            };
            control = std::move(box);
            break;
        }
        [[fallthrough]];
    case Type::Text:
    case Type::Path:
    case Type::PathList:
    case Type::Table:
    case Type::Record: {
        auto editor = std::make_unique<juce::TextEditor>();
        editor->setFont(look::font(look::fontField));
        editor->setIndents(4, 2);
        // A table is kept by the windows themselves (window.zoom, N4) and a record by its
        // own dialogs (the channel configuration, N20): shown, not typed.
        editor->setReadOnly(s.type == Type::Table || s.type == Type::Record);
        auto *raw = editor.get();
        auto send = [this, raw] {
            switch (setting.type) {
            case Type::Int:
                commit(static_cast<std::int64_t>(raw->getText().getLargeIntValue()));
                break;
            case Type::Real:
                if (const auto parsed = valueNumber(raw->getText()))
                    commit(*parsed);
                else
                    refresh();
                break;
            case Type::PathList:
                commit(list(raw->getText()));
                break;
            case Type::Table:
            case Type::Record:
                break;
            default:
                commit(raw->getText().toStdString());
            }
        };
        editor->onReturnKey = send;
        editor->onFocusLost = send;
        control = std::move(editor);
        break;
    }
    }
    // A project's settings are changed by their ops and a device's are kept with the
    // device: shown here with their mark, changed where they live (R-03).
    control->setEnabled(s.scope == Scope::App && available_);
    control->setTitle(getTitle());
    addAndMakeVisible(*control);
    if (s.key == "library.userLibrary" || s.key == "library.contentFolders" || s.key == "files.startTemplate" ||
        s.key == "cache.folder") {
        pathPicker_ = std::make_unique<juce::TextButton>(s.type == Type::PathList ? "Add Folder..." : "Browse...");
        pathPicker_->setColour(juce::TextButton::buttonColourId, look::button);
        pathPicker_->onClick = [this] { panel_.choosePath(setting); };
        addAndMakeVisible(*pathPicker_);
    }
    addMouseListener(this, true);
    refresh();
}
void SettingRow::refresh() {
    const auto value = panel_.value(setting);
    if (auto *button = dynamic_cast<juce::TextButton *>(control.get())) {
        const bool on = value.is_boolean() && value.get<bool>();
        button->setToggleState(on, juce::dontSendNotification);
        button->setButtonText(on ? "On" : "Off");
    } else if (auto *chooser = dynamic_cast<juce::ComboBox *>(control.get())) {
        auto choice = legacyThemeChoice(setting, value) ? setting.defaultValue : value;
        const bool mapped = stagedTripletChoice(setting, choice);
        if (mapped)
            choice = std::string(recordQuantizeEntry(setting, choice)->grid);
        int id = 0;
        for (std::size_t i = 0; i < setting.choices.size(); ++i)
            if (setting.choices[i] == choice)
                id = static_cast<int>(i) + 1;
        // A mapped triplet shows its base's words with no item selected, so picking that base still stores it.
        chooser->setSelectedId(mapped ? 0 : id, juce::dontSendNotification);
        if (mapped)
            for (auto *child : chooser->getChildren())
                if (auto *shown = dynamic_cast<juce::Label *>(child))
                    shown->setText(chooser->getItemText(chooser->indexOfItemId(id)), juce::dontSendNotification);
    } else if (auto *box = dynamic_cast<juce::Slider *>(control.get())) {
        box->setColour(juce::Slider::textBoxTextColourId, look::text);
        if (value.is_number())
            box->setValue(value.get<double>(), juce::dontSendNotification);
    } else if (auto *editor = dynamic_cast<juce::TextEditor *>(control.get())) {
        // A typed field shows what is stored, an empty one empty.
        if (!editor->hasKeyboardFocus(true))
            editor->setText(value.is_string() ? juce::String::fromUTF8(value.get<std::string>().c_str()) : text(value),
                            false);
    }
}
void SettingRow::commit(const Value &v) {
    panel_.change(setting, v);
    refresh();
}
void SettingRow::resized() {
    // Live's controls sit at one place on every page, sized by kind.
    int width = kWide;
    switch (setting.type) {
    case Type::Bool:
    case Type::Int:
    case Type::Real:
        width = kNarrow;
        break;
    case Type::Text:
    case Type::Path:
    case Type::PathList:
    case Type::Table:
    case Type::Record:
        width = std::max(kWide, getWidth() - kControlX - 16);
        break;
    case Type::Choice:
        break;
    }
    width = std::min(width, std::max(40, getWidth() - kControlX - (available_ ? 8 : 152)));
    juce::Rectangle<int> field(kControlX, 3, width, kHeight - 6);
    if (pathPicker_)
        pathPicker_->setBounds(field.removeFromRight(std::min(88, width / 2)).withTrimmedLeft(4));
    control->setBounds(field);
}
void SettingRow::focusOfChildComponentChanged(FocusChangeType cause) {
    // Marked where the keyboard put the focus, as Live 12's focus ring; a click marks nothing, nor
    // does the focus moving inside the control a click focused (its typed entry opening and closing).
    const bool inside = control->hasKeyboardFocus(true);
    if (!inside)
        clickFocus_ = false;
    else if (cause == focusChangedByMouseClick)
        clickFocus_ = true;
    const bool now = inside && !clickFocus_;
    if (now != keyFocus_) {
        keyFocus_ = now;
        repaint();
    }
}
void SettingRow::paint(juce::Graphics &g) {
    if (keyFocus_) {
        g.setColour(look::accent);
        g.drawRect(control->getBounds().expanded(1), 1);
    }
    g.setColour(setting.scope == Scope::App && available_ && isEnabled() ? look::text : look::textDim);
    g.setFont(look::font(look::fontHeading));
    int right = kControlX - 8;
    // The scope's mark beside the name when the value is not the application's (R-03).
    if (setting.scope != Scope::App) {
        const juce::Rectangle<float> pill(static_cast<float>(right - 48), 4, 46, kHeight - 8);
        right -= 52;
        g.setColour(look::field);
        g.fillRoundedRectangle(pill, pill.getHeight() / 2);
        g.setColour(look::text);
        g.setFont(look::font(look::fontCaption));
        g.drawText(setting.scope == Scope::Project ? "Project" : "Device", pill, juce::Justification::centred);
        g.setColour(look::textDim);
        g.setFont(look::font(look::fontHeading));
    }
    g.drawText(getTitle(), kLabelX, 0, std::max(0, right - kLabelX), kHeight, juce::Justification::centredLeft,
               true);
    if (!available_) {
        g.setFont(look::font(look::fontCaption));
        g.drawFittedText(unavailable, getLocalBounds().withTrimmedLeft(control->getRight() + 8).withTrimmedRight(4),
                         juce::Justification::centredLeft, 1);
    }
}
void SettingRow::mouseEnter(const juce::MouseEvent &) {
    panel_.setHelp(getTitle() + ": " + getTooltip());
}
SettingsHeading::SettingsHeading(const juce::String &words) {
    setTitle(words);
    setInterceptsMouseClicks(false, false);
}
void SettingsHeading::paint(juce::Graphics &g) {
    const auto font = look::font(look::fontHeading, true);
    g.setFont(font);
    g.setColour(look::text);
    const int x = SettingRow::kLabelX;
    g.drawText(getTitle(), x, 0, getWidth() - x, getHeight(), juce::Justification::centredLeft);
    const int end = x + juce::roundToInt(juce::GlyphArrangement::getStringWidth(font, getTitle())) + 12;
    g.setColour(look::outline);
    g.fillRect(end, getHeight() / 2, std::max(0, getWidth() - end - 16), 1);
}
SettingsPageList::SettingsPageList(SettingsPanel &panel) : panel_(panel) {
    setWantsKeyboardFocus(true);
    setTitle("Settings pages");
}
juce::StringArray SettingsPageList::lines(const std::string &page) {
    juce::StringArray out;
    for (auto word : juce::StringArray::fromTokens(juce::String::fromUTF8(page.c_str()), " ", ""))
        if (word != "&" && word.isNotEmpty())
            out.add(word.trimCharactersAtEnd(","));
    return out;
}
std::vector<juce::Rectangle<int>> SettingsPageList::tabs() const {
    // Live's tabs: 19 units for a line and 15 for each more, 7 between them; a wider gap after
    // Live's ten, before ADI's own pages.
    std::vector<juce::Rectangle<int>> out;
    int y = 6 - scroll_;
    const auto &names = panel_.pageNames();
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i == kLiveTabs.size())
            y += kOwnGap;
        const int height = 19 + 15 * std::max(0, lines(names[i]).size() - 1);
        out.emplace_back(7, y, getWidth() - 7, height);
        y += height + 7;
    }
    return out;
}
int SettingsPageList::contentHeight() const {
    const auto rects = tabs();
    return rects.empty() ? 0 : rects.back().getBottom() + scroll_ + 6;
}
void SettingsPageList::scrollTo(int y) {
    const int clamped = std::clamp(y, 0, std::max(0, contentHeight() - getHeight()));
    if (clamped != scroll_) {
        scroll_ = clamped;
        repaint();
    }
}
void SettingsPageList::reveal() {
    // The open tab in view, as the keyboard moves through the pages.
    const auto &names = panel_.pageNames();
    const auto at = std::find(names.begin(), names.end(), panel_.page());
    if (at == names.end())
        return;
    const auto r = tabs()[static_cast<std::size_t>(at - names.begin())];
    if (r.getY() < 0)
        scrollTo(scroll_ + r.getY() - 6);
    else if (r.getBottom() > getHeight())
        scrollTo(scroll_ + r.getBottom() - getHeight() + 6);
}
void SettingsPageList::mouseWheelMove(const juce::MouseEvent &, const juce::MouseWheelDetails &wheel) {
    // When the tabs are taller than the window, the wheel scrolls them.
    scrollTo(scroll_ - juce::roundToInt(wheel.deltaY * 120.f));
}
void SettingsPageList::resized() { scrollTo(scroll_); }
void SettingsPageList::paint(juce::Graphics &g) {
    const auto rects = tabs();
    const auto &names = panel_.pageNames();
    for (std::size_t i = 0; i < names.size(); ++i) {
        const bool open = !panel_.finding() && names[i] == panel_.page();
        // The open tab runs on into its page; the others stop short of it. Each is the shared tabs'
        // (language.png part D): the open one raised, its right corners square where it meets its
        // page and no edge there; the others on the tabs' ground, their names dim.
        const auto r = open ? rects[i].toFloat() : rects[i].toFloat().withTrimmedRight(7);
        if (open) {
            const auto shape = [](juce::Rectangle<float> b) {
                juce::Path p;
                p.addRoundedRectangle(b.getX(), b.getY(), b.getWidth(), b.getHeight(), look::radiusControl,
                                      look::radiusControl, true, false, true, false);
                return p;
            };
            g.setColour(look::tabOn);
            g.fillPath(shape(r));
            juce::Graphics::ScopedSaveState keep(g);
            juce::Path edge;
            edge.addRectangle(r.withTrimmedRight(look::hairline));
            g.reduceClipRegion(edge);
            g.setColour(look::tabOnEdge);
            g.strokePath(shape(r.reduced(look::hairline / 2)), juce::PathStrokeType(look::hairline));
        } else {
            g.setColour(look::tabsBack);
            g.fillRoundedRectangle(r, look::radiusControl);
        }
        g.setColour(open ? look::text : look::textDim);
        g.setFont(look::font(look::fontHeading, open));
        int y = rects[i].getY() + 2;
        for (const auto &line : lines(names[i])) {
            g.drawText(line, rects[i].getX() + 10, y, rects[i].getWidth() - 12, 15, juce::Justification::centredLeft);
            y += 15;
        }
    }
}
void SettingsPageList::mouseDown(const juce::MouseEvent &e) {
    const auto rects = tabs();
    for (std::size_t i = 0; i < rects.size(); ++i)
        if (rects[i].contains(e.getPosition()))
            panel_.showPage(panel_.pageNames()[i]);
}
bool SettingsPageList::keyPressed(const juce::KeyPress &k) {
    // With the chooser focused, the arrows move between the pages (Live 12 §40.1.2).
    const auto &names = panel_.pageNames();
    const auto at = std::find(names.begin(), names.end(), panel_.page());
    if (at == names.end())
        return false;
    if (k.getKeyCode() == juce::KeyPress::downKey && at + 1 != names.end()) {
        panel_.showPage(*(at + 1));
        return true;
    }
    if (k.getKeyCode() == juce::KeyPress::upKey && at != names.begin()) {
        panel_.showPage(*(at - 1));
        return true;
    }
    return false;
}
SettingsPanel::SettingsPanel(settings::AppSettings &settingsStore,
                             std::function<std::unique_ptr<juce::Component>()> audioDevices)
    : store(settingsStore), makeAudio_(std::move(audioDevices)) {
    for (const auto &tab : settingsTabs())
        pageNames_.push_back(tab.name);
    setLookAndFeel(&look::liveLook());
    setTitle("Settings");
    setWantsKeyboardFocus(true);
    search.setTextToShowWhenEmpty("Find a setting", look::textFaint);
    search.setTitle("Find a setting");
    search.setFont(look::font(look::fontHeading));
    search.setIndents(8, 3);
    search.onTextChange = [this] { find(search.getText()); };
    search.onEscapeKey = [this] {
        if (onClose)
            onClose();
    };
    defaults.setTooltip("Puts every setting on this tab back to its default, after asking.");
    defaults.setColour(juce::TextButton::buttonColourId, look::button);
    defaults.onClick = [this] {
        if (page_.empty() || settingsTab(page_) == nullptr)
            return;
        juce::Component::SafePointer<SettingsPanel> panel(this);
        const auto shown = page_;
        auto restore = [panel, shown] {
            if (panel != nullptr && panel->page_ == shown)
                panel->restoreDefaults();
        };
        if (onAskRestoreDefaults) {
            onAskRestoreDefaults(shown, std::move(restore));
            return;
        }
        const auto options =
            juce::MessageBoxOptions()
                .withIconType(juce::MessageBoxIconType::QuestionIcon)
                .withTitle("Restore Defaults")
                .withMessage("Put every setting on the " + juce::String::fromUTF8(shown.c_str()) +
                             " tab back to its default? This cannot be undone.")
                .withButton(juce::MessageBoxButtonOptions("Cancel", 0)
                                .withRole(juce::MessageBoxButtonRole::cancel)
                                .withPreferredAction())
                .withButton(juce::MessageBoxButtonOptions("Restore Defaults", 1)
                                .withRole(juce::MessageBoxButtonRole::destroy))
                .withAssociatedComponent(this);
        restorePrompt_ = juce::AlertWindow::showScopedAsync(options, [restore = std::move(restore)](int answer) {
            if (answer == 1)
                restore();
        });
    };
    rescanPlugins.setTooltip("Scans the plug-in folders again, in the background.");
    rescanPlugins.setColour(juce::TextButton::buttonColourId, look::button);
    restoreWarnings.setColour(juce::TextButton::buttonColourId, look::button);
    restoreWarnings.onClick = [this] {
        if (const auto *prompt = settings::find("editing.importOptions"))
            change(*prompt, "ask");
    };
    rescanPlugins.onClick = [this] {
        // A scan that starts shows as Cancel and the spinner (SC-651); one refused says why.
        const auto why = onRescanPlugins ? onRescanPlugins() : std::string();
        if (!why.empty())
            setHelp(juce::String::fromUTF8(why.c_str()));
    };
    cancelPluginScan.setTooltip("Stops the plug-in scan.");
    cancelPluginScan.setColour(juce::TextButton::buttonColourId, look::button);
    cancelPluginScan.onClick = [this] {
        if (onCancelPluginScan)
            onCancelPluginScan();
    };
    scroll_.setViewedComponent(&content_, false);
    scroll_.setScrollBarsShown(true, false);
    for (auto *c : std::initializer_list<juce::Component *>{&search, &pageList, &scroll_, &defaults})
        addAndMakeVisible(c);
    addChildComponent(rescanPlugins);
    addChildComponent(restoreWarnings);
    addChildComponent(cancelPluginScan);
    addChildComponent(pluginScanSpinner);
    if (!pageNames_.empty())
        showPage(pageNames_.front());
}
SettingsPanel::~SettingsPanel() {
    if (audio_)
        audio_->removeComponentListener(this);
    setLookAndFeel(nullptr);
}
void SettingsPanel::componentMovedOrResized(juce::Component &component, bool, bool wasResized) {
    if (wasResized && &component == audio_.get() && audio_->isVisible())
        layoutRows();
}
void SettingsPanel::restoreDefaults() {
    if (page_ == "Audio" && canRestoreAudioDefaults) {
        std::string refused;
        if (!canRestoreAudioDefaults(refused)) {
            if (!refused.empty())
                setHelp(juce::String::fromUTF8(refused.c_str()));
            return;
        }
        setHelp({}); // Clear the reason from a refused attempt before retrying.
    }
    // The tab's own settings, the application's (a project's are its ops', a device's its own).
    const settings::ChangeContext who{settings::Actor::User, {}, juce::Time::currentTimeMillis() * 1000};
    bool anyReset = false;
    std::string resetError;
    if (const auto *tab = settingsTab(page_))
        for (const auto &group : tab->groups)
            for (const auto *setting : group.settings)
                if (setting->scope == settings::Scope::App && settingAvailable(setting->key)) {
                    std::string refused;
                    if (store.reset(setting->key, who, refused))
                        anyReset = true;
                    else if (resetError.empty())
                        resetError = std::move(refused);
                }
    if (!anyReset && !resetError.empty()) {
        setHelp("Not saved: " + juce::String::fromUTF8(resetError.c_str()));
        return;
    }
    if (page_ == "Audio")
        testTone_ = false;
    if (onChange)
        onChange();
    std::string why;
    if (!store.save(why))
        setHelp("Not saved: " + juce::String::fromUTF8(why.c_str()));
    if (page_ == "Audio") {
        if (onRestoreAudioDefaults)
            onRestoreAudioDefaults();
        if (auto *head = dynamic_cast<SettingsPageHead *>(audio_.get()))
            head->refreshFromSettings();
    }
    for (auto &row : rows_)
        row->refresh();
}
void SettingsPanel::showPage(const std::string &name) {
    if (search.getText().isNotEmpty())
        search.clear();
    page_ = name;
    rows_.clear();
    headings_.clear();
    order_.clear();
    // The Audio page opens with Live's device choosers: driver, devices, rate, buffer.
    if (name == "Audio" && makeAudio_ && !audio_) {
        audio_ = makeAudio_();
        if (audio_) {
            content_.addChildComponent(*audio_);
            audio_->addComponentListener(this);
        }
    }
    if (name == "Tempo & MIDI" && midiPorts && !midi_) {
        midi_ = midiPorts();
        if (midi_)
            content_.addChildComponent(*midi_);
    }
    if (midi_) {
        midi_->setVisible(name == "Tempo & MIDI");
        if (name == "Tempo & MIDI")
            order_.push_back(midi_.get());
    }
    if (name == "Shortcuts" && shortcutKeys && !shortcuts_) {
        shortcuts_ = shortcutKeys();
        if (shortcuts_)
            content_.addChildComponent(*shortcuts_);
    }
    if (shortcuts_) {
        shortcuts_->setVisible(name == "Shortcuts");
        if (name == "Shortcuts")
            order_.push_back(shortcuts_.get());
    }
    if (audio_) {
        audio_->setVisible(name == "Audio");
        if (name == "Audio")
            order_.push_back(audio_.get());
    }
    // The tab's groups, each under its heading: Live's settings first, in Live's order, then ADI's
    // on the same tab (settings_tabs.hpp).
    if (const auto *tab = settingsTab(name))
        for (const auto &group : tab->groups) {
            headings_.push_back(std::make_unique<SettingsHeading>(juce::String::fromUTF8(group.heading.c_str())));
            content_.addAndMakeVisible(*headings_.back());
            order_.push_back(headings_.back().get());
            for (const auto *s : group.settings) {
                // What the device chooser shows is not listed twice under it.
                // The MIDI Ports table stands for the record's own row.
                if (midi_ && name == "Tempo & MIDI" && s->key.rfind("midi.port", 0) == 0) // the record and its rows
                    continue;
                if (shortcuts_ && name == "Shortcuts" && s->key == "shortcuts.overrides")
                    continue;
                if (audio_ && name == "Audio" &&
                    (s->key == "audio.driverType" || s->key == "audio.linuxBackend" ||
                     s->key == "audio.inputDevice" || s->key == "audio.outputDevice" ||
                     s->key == "audio.sampleRate" || s->key == "audio.bufferSize"))
                    continue;
                rows_.push_back(std::make_unique<SettingRow>(*this, *s));
                // A row the page's head holds stands among the head's own controls, not in the list.
                if (auto *head = dynamic_cast<SettingsPageHead *>(audio_.get());
                    head != nullptr && name == "Audio" && head->hold(s->key, *rows_.back()))
                    continue;
                content_.addAndMakeVisible(*rows_.back());
                order_.push_back(rows_.back().get());
            }
            // A heading whose settings all stand elsewhere on the page heads nothing.
            if (order_.back() == headings_.back().get()) {
                order_.pop_back();
                headings_.pop_back();
            }
        }
    showPluginScan(true);
    restoreWarnings.setVisible(name == "Display & Input");
    scroll_.setViewPosition(0, 0);
    layoutRows();
    pageList.reveal();
    pageList.repaint();
}
void SettingsPanel::find(const juce::String &query) {
    if (query.isEmpty()) {
        showPage(page_);
        return;
    }
    rows_.clear();
    headings_.clear();
    order_.clear();
    // The matches under their tabs' names, in the tabs' order and each tab's.
    const auto hits = settings::search(query.toStdString());
    for (const auto &tab : settingsTabs()) {
        bool headed = false;
        for (const auto &group : tab.groups)
            for (const auto *s : group.settings) {
                if (std::find(hits.begin(), hits.end(), s) == hits.end())
                    continue;
                if (!headed) {
                    headed = true;
                    headings_.push_back(std::make_unique<SettingsHeading>(juce::String::fromUTF8(tab.name.c_str())));
                    content_.addAndMakeVisible(*headings_.back());
                    order_.push_back(headings_.back().get());
                }
                rows_.push_back(std::make_unique<SettingRow>(*this, *s));
                content_.addAndMakeVisible(*rows_.back());
                order_.push_back(rows_.back().get());
            }
    }
    if (audio_)
        audio_->setVisible(false);
    if (midi_)
        midi_->setVisible(false);
    if (shortcuts_)
        shortcuts_->setVisible(false);
    // Restoring defaults is a page's; the results are no page.
    showPluginScan(false);
    restoreWarnings.setVisible(false);
    setHelp(rows_.empty() ? juce::String("Nothing matches.")
                          : juce::String(static_cast<int>(rows_.size())) +
                                (rows_.size() == 1 ? " setting matches." : " settings match."));
    scroll_.setViewPosition(0, 0);
    layoutRows();
    pageList.repaint();
}
void SettingsPanel::setPluginScanning(bool scanning) {
    if (scanning == pluginScanning_)
        return;
    pluginScanning_ = scanning;
    showPluginScan(!finding());
}
void SettingsPanel::showPluginScan(bool onPage) {
    // SC-651: while the plug-ins scan, Live 12's Plug-Ins page shows a spinner and Cancel in Rescan's place
    // and greys its other controls, here or among a search's results.
    const bool plugIns = onPage && page_ == "Plug-Ins";
    rescanPlugins.setVisible(plugIns && !pluginScanning_ && onRescanPlugins != nullptr);
    cancelPluginScan.setVisible(plugIns && pluginScanning_ && onCancelPluginScan != nullptr);
    pluginScanSpinner.setVisible(cancelPluginScan.isVisible());
    defaults.setEnabled(onPage && !(plugIns && pluginScanning_));
    for (auto &row : rows_) {
        row->setEnabled(!pluginScanning_ || tabOf(row->setting) != "Plug-Ins");
        row->repaint();
    }
}
void SettingsSpinner::paint(juce::Graphics &g) {
    // Three quarters of a ring, turned an eighth at each step.
    const auto area = getLocalBounds().toFloat().reduced(2.f);
    const auto radius = std::min(area.getWidth(), area.getHeight()) / 2.f;
    juce::Path arc;
    arc.addCentredArc(area.getCentreX(), area.getCentreY(), radius, radius,
                      juce::MathConstants<float>::twoPi * static_cast<float>(step_) / 8.f, 0.f,
                      juce::MathConstants<float>::pi * 1.5f, true);
    g.setColour(look::textDim);
    g.strokePath(arc, juce::PathStrokeType(1.5f));
}
void SettingsSpinner::follow() {
    if (!isShowing())
        stopTimer();
    else if (!isTimerRunning())
        startTimerHz(12);
}
void SettingsSpinner::timerCallback() {
    step_ = (step_ + 1) % 8;
    if (isShowing())
        repaint();
}
void SettingsPanel::layoutRows() {
    const int width = std::max(0, scroll_.getWidth() - scroll_.getScrollBarThickness());
    int y = 0;
    for (auto *c : order_) {
        const int height = c == audio_.get() || c == midi_.get() || c == shortcuts_.get() ? c->getHeight()
                           : dynamic_cast<SettingsHeading *>(c) != nullptr ? SettingsHeading::kHeight
                                                                            : SettingRow::kHeight;
        c->setBounds(0, y, width, height);
        y += height;
    }
    content_.setSize(width, y + 8);
}
void SettingsPanel::refreshValues() {
    for (auto &row : rows_)
        row->refresh();
    if (auto *head = dynamic_cast<SettingsPageHead *>(audio_.get()))
        head->refreshFromSettings();
}
void SettingsPanel::setHelp(const juce::String &text) {
    if (text == help_)
        return;
    help_ = text;
    repaint(pageArea().withTrimmedTop(std::max(0, pageArea().getHeight() - kHelpHeight)));
}
void SettingsPanel::choosePath(const settings::Setting &setting) {
    if (pathChooser_)
        return;
    const bool choosingTemplate = setting.key == "files.startTemplate";
    const auto value = store.get(setting.key);
    const auto last = value.is_array() && !value.empty() ? value.back() : value;
    auto start = juce::File::getSpecialLocation(juce::File::userHomeDirectory);
    if (last.is_string() && !last.get_ref<const std::string &>().empty()) {
        const auto previous = juce::File::getCurrentWorkingDirectory().getChildFile(
            juce::String::fromUTF8(last.get_ref<const std::string &>().c_str()));
        if (choosingTemplate ? previous.existsAsFile() : previous.isDirectory())
            start = previous;
    }
    const char *title = choosingTemplate ? "Choose the default project template"
                      : setting.type == Type::PathList ? "Add a sample folder"
                      : setting.key == "cache.folder" ? "Choose the decoding cache folder"
                                                      : "Choose the User Library";
    pathChooser_ = std::make_unique<juce::FileChooser>(title, start, choosingTemplate ? "*.adi" : "*");
    juce::Component::SafePointer<SettingsPanel> safe(this);
    const int chooserFlags = juce::FileBrowserComponent::openMode |
        (choosingTemplate ? juce::FileBrowserComponent::canSelectFiles : juce::FileBrowserComponent::canSelectDirectories);
    pathChooser_->launchAsync(chooserFlags, [safe, key = setting.key, choosingTemplate](const juce::FileChooser &chooser) {
        if (!safe)
            return;
        const auto selected = chooser.getResult();
        if (const auto *chosen = settings::find(key); chosen && selected != juce::File{}) {
            if (choosingTemplate) {
                if (selected.existsAsFile())
                    safe->change(*chosen, selected.getFullPathName().toStdString());
                else
                    safe->setHelp("Choose an existing project file.");
            } else {
                safe->acceptLibraryFolder(*chosen, selected);
            }
            safe->refreshValues();
        }
        juce::MessageManager::callAsync([safe] {
            if (safe)
                safe->pathChooser_.reset();
        });
    });
}
bool SettingsPanel::acceptLibraryFolder(const settings::Setting &setting, const juce::File &folder) {
    if (!folder.isDirectory()) {
        setHelp("Choose an existing folder.");
        return false;
    }
    if (setting.key == "library.userLibrary" || setting.key == "cache.folder")
        return change(setting, folder.getFullPathName().toStdString());
    if (setting.key != kContentFolders)
        return false;
    const auto folders = store.get(setting.key);
    const auto path = media::pathFromUtf8(folder.getFullPathName().toStdString());
    const auto edited = editContentFolders(folders, std::span{&path, 1}, ContentFolderEdit::Add);
    return edited == folders || change(setting, edited);
}
bool SettingsPanel::change(const settings::Setting &s, const settings::Value &v) {
    // Applied at once and written at once: Live has no OK button (Master Reference V.1).
    std::string why;
    if (!settingAvailable(s.key)) {
        setHelp(unavailable);
        return false;
    }
    // A speaker test runs only by request in this Settings window. The momentary On
    // switch is never written to disk, so reopening ADI cannot start a tone.
    if (s.key == "audio.testTone" && v.is_boolean()) {
        testTone_ = v.get<bool>();
        if (onChange)
            onChange();
        return true;
    }
    if (!store.set(s.key, v, {settings::Actor::User, {}, juce::Time::currentTimeMillis() * 1000}, why)) {
        setHelp(juce::String::fromUTF8(why.c_str()));
        return false;
    }
    // The value is in force from here, written or not.
    if (onChange)
        onChange();
    if (s.key == "lookfeel.theme" || s.key == "lookfeel.contrast") {
        search.setTextToShowWhenEmpty("Find a setting", look::textFaint);
        refreshValues();
        repaint();
    }
    if (!store.save(why)) {
        setHelp("Not saved: " + juce::String::fromUTF8(why.c_str()));
        return false;
    }
    return true;
}
settings::Value SettingsPanel::value(const settings::Setting &s) const {
    return s.key == "audio.testTone" ? settings::Value(testTone_) : store.get(s.key);
}
void SettingsPanel::stopTestTone() {
    if (!testTone_)
        return;
    testTone_ = false;
    if (onChange)
        onChange();
    refreshValues();
}
juce::Rectangle<int> SettingsPanel::pageArea() const noexcept {
    return {kPageListWidth, 6, std::max(0, getWidth() - kPageListWidth - 7), std::max(0, getHeight() - 12)};
}
void SettingsPanel::resized() {
    const auto page = pageArea();
    pageList.setBounds(0, 0, kPageListWidth, getHeight());
    // ADI's Find box at the page's head (R-02); Live has none.
    search.setBounds(page.getX() + SettingRow::kLabelX, page.getY() + 10,
                     std::max(0, page.getWidth() - 2 * SettingRow::kLabelX), 19);
    scroll_.setBounds(page.getX(), page.getY() + 36, page.getWidth(),
                      std::max(0, page.getHeight() - 36 - kHelpHeight));
    defaults.setBounds(page.getRight() - 133, page.getBottom() - 27, 120, 18);
    rescanPlugins.setBounds(page.getRight() - 133 - 8 - 80, page.getBottom() - 27, 80, 18);
    restoreWarnings.setBounds(page.getRight() - 133 - 8 - 204, page.getBottom() - 27, 204, 18);
    cancelPluginScan.setBounds(rescanPlugins.getBounds());
    pluginScanSpinner.setBounds(rescanPlugins.getX() - 22, page.getBottom() - 27, 18, 18);
    layoutRows();
}
void SettingsPanel::paint(juce::Graphics &g) {
    // Live's window: the frame's grey, the page a lighter panel with round corners.
    g.fillAll(look::frame);
    const auto page = pageArea();
    g.setColour(look::panel);
    g.fillRoundedRectangle(page.toFloat(), look::radiusPanel);
    // ADI's help line at the page's foot: what the setting under the mouse does (R-02).
    const juce::Rectangle<int> foot(page.getX() + SettingRow::kLabelX, page.getBottom() - kHelpHeight + 4,
                                    page.getWidth() - 2 * SettingRow::kLabelX, kHelpHeight - 36);
    g.setColour(look::outline);
    g.fillRect(foot.getX(), foot.getY() - 4, foot.getWidth(), 1);
    g.setColour(look::text);
    g.setFont(look::font(look::fontBody));
    g.drawFittedText(help_, foot.withTrimmedTop(2), juce::Justification::topLeft, 2, 1.f);
}
bool SettingsPanel::keyPressed(const juce::KeyPress &k) {
    if (k == juce::KeyPress::escapeKey) {
        if (onClose)
            onClose();
        return true;
    }
    const auto mods = k.getModifiers();
    const bool plainTab = k.isKeyCode(juce::KeyPress::tabKey) && !mods.isCommandDown() &&
                          !mods.isCtrlDown() && !mods.isAltDown();
    if (plainTab && defaults.isEnabled() && store.get("lookfeel.tabMovesFocus") == true) {
        auto *focused = juce::Component::getCurrentlyFocusedComponent();
        const bool backwards = mods.isShiftDown();
        if ((backwards && focused == &pageList) || (!backwards && focused == &defaults)) {
            if (store.get("lookfeel.wrapTabNavigation") == true) {
                if (backwards)
                    defaults.grabKeyboardFocus();
                else
                    pageList.grabKeyboardFocus();
            }
            return true;
        }
    }
    // Ctrl+Tab (Option+Tab on the Mac) moves between the pages; Shift goes back
    // (Live 12 §40.1.2).
    if (k.getKeyCode() == juce::KeyPress::tabKey && (mods.isCtrlDown() || mods.isAltDown()) &&
        !pageNames_.empty()) {
        auto at = std::find(pageNames_.begin(), pageNames_.end(), page_);
        const auto n = static_cast<std::ptrdiff_t>(pageNames_.size());
        const auto i = at == pageNames_.end() ? 0 : at - pageNames_.begin();
        const auto next = (i + (mods.isShiftDown() ? n - 1 : 1)) % n;
        showPage(pageNames_[static_cast<std::size_t>(next)]);
        return true;
    }
    return false;
}
SettingsWindow::SettingsWindow(settings::AppSettings &store,
                               std::function<std::unique_ptr<juce::Component>()> audioDevices, juce::Component *owner)
    : juce::DocumentWindow("Settings", look::panel, juce::DocumentWindow::closeButton, true), owner_(owner) {
    setUsingNativeTitleBar(true);
    auto panel = std::make_unique<SettingsPanel>(store, std::move(audioDevices));
    panel->onClose = [this] { setVisible(false); };
    panel_ = panel.get();
    setContentOwned(panel.release(), false);
    setResizable(true, false);
    setResizeLimits(500, 560, 2000, 1600);
    // Keep the resized dimensions. Every opening centres them on the main window.
    restorePlace(*this, store, "settings", 560, 680);
    place.save = [this, &store] {
        std::string why;
        if (!keepPlace(*this, store, "settings", why))
            panel_->setHelp("The window's place was not kept: " + juce::String::fromUTF8(why.c_str()));
    };
}
SettingsWindow::~SettingsWindow() { place.flush(); }
void SettingsWindow::closeButtonPressed() {
    place.flush();
    setVisible(false);
}
void SettingsWindow::resized() {
    DocumentWindow::resized();
    if (isVisible())
        place.moved();
}
void SettingsWindow::parentSizeChanged() {
    DocumentWindow::parentSizeChanged();
    keepReachable(*this);
}
void SettingsWindow::visibilityChanged() {
    if (isVisible()) {
        if (isFullScreen())
            setFullScreen(false);
        const auto &displays = juce::Desktop::getInstance().getDisplays();
        const auto *display = owner_ ? displays.getDisplayForRect(owner_->getScreenBounds())
                                     : displays.getPrimaryDisplay();
        int width = getWidth();
        int height = getHeight();
        juce::Rectangle<int> area;
        if (display != nullptr) {
            area = display->userBounds.toNearestInt();
            if (!area.isEmpty()) {
                const int minW = std::min(500, area.getWidth());
                const int minH = std::min(560, area.getHeight());
                setResizeLimits(minW, minH, 2000, 1600);
                width = std::clamp(width, minW, area.getWidth());
                height = std::clamp(height, minH, area.getHeight());
            }
        }
        if (owner_)
            centreAroundComponent(owner_, width, height);
        else
            centreWithSize(width, height);
        if (!area.isEmpty())
            setBounds(getBounds().constrainedWithin(area));
        keepReachable(*this);
    }
    if (!quiet)
        DocumentWindow::visibilityChanged();
    if (panel_ && !isVisible())
        panel_->stopTestTone();
}
} // namespace adi::ui
