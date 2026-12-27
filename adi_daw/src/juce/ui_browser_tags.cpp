// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_browser.hpp"
#include "ui_browser_tag_groups.hpp"
#include "ui_look.hpp"
#include "ui_shell.hpp"
#include <algorithm>

namespace adi::ui {
namespace browser_tags {
bool carries(const LibraryFile *file, const std::string &tag) {
    return file && std::ranges::find(file->tags, tag) != file->tags.end();
}
class TagButton final : public juce::TextButton {
  public:
    explicit TagButton(const juce::String &caption) : juce::TextButton(caption) {
        setComponentID(caption);
        setWantsKeyboardFocus(false);
        setMouseClickGrabsKeyboardFocus(false);
        setColour(buttonColourId, look::columnHead);
        setColour(buttonOnColourId, look::selection);
        setColour(textColourOffId, look::text);
        setColour(textColourOnId, look::text);
    }
    std::function<void()> multiple;
    void mouseDown(const juce::MouseEvent &event) override {
        if (multiple && event.mods.isCommandDown()) {
            if (isEnabled()) {
                const auto action = multiple;
                action();
            }
            return;
        }
        juce::TextButton::mouseDown(event);
    }
};
class FilterSwitch final : public juce::Button {
  public:
    explicit FilterSwitch(bool menu) : juce::Button(menu ? "Filter View Menu" : "Show Filters"), menu_(menu) {
        setComponentID(getName());
        setTooltip(getName());
        setWantsKeyboardFocus(false);
    }
    void paintButton(juce::Graphics &g, bool over, bool down) override {
        g.setColour(getToggleState() || down ? look::accent : over ? look::text : look::textDim);
        const float centre = static_cast<float>(getWidth()) / 2.f;
        if (menu_) {
            juce::Path triangle;
            triangle.addTriangle(centre - 4.f, 9.f, centre + 4.f, 9.f, centre, 13.f);
            g.fillPath(triangle);
        } else {
            for (int i = 0; i < 3; ++i) {
                const float span = 7.f - static_cast<float>(i) * 2.5f;
                const float y = 6.f + static_cast<float>(i) * 4.f;
                g.drawLine(centre - span, y, centre + span, y, 1.5f);
            }
        }
    }
  private:
    bool menu_;
};
} // namespace browser_tags
using namespace browser_tags;

// SC-140. A label remembers its own active tags. A new label starts with
// the identities of the matches and no active tags of its own.
struct BrowserPanel::TagView {
    BrowserPanel &panel;
    FilterSwitch toggle{false}, menu{true};
    juce::Component body;
    juce::Viewport viewport;
    juce::TextEditor add;
    juce::Label count;
    TagButton clear{"Clear"}, save{"Add Label"};
    std::vector<std::unique_ptr<TagButton>> buttons;
    std::vector<std::unique_ptr<juce::Label>> headings;
    std::map<std::string, TagSet> byLabel;
    TagSet available, possible;
    bool editing = false, layingOut = false;

    explicit TagView(BrowserPanel &browser) : panel(browser) {
        panel.addAndMakeVisible(toggle);
        panel.addAndMakeVisible(menu);
        panel.addChildComponent(viewport);
        viewport.setScrollBarsShown(true, false);
        viewport.setViewedComponent(&body, false);
        for (juce::Component *child : std::initializer_list<juce::Component *>{&add, &count, &clear, &save})
            body.addChildComponent(child);
        add.setTitle("Add Tag");
        add.setComponentID("Add Tag");
        add.setTextToShowWhenEmpty("Add Tag...", look::textDim);
        count.setFont(look::font(look::fontField));
        count.setColour(juce::Label::textColourId, look::textDim);
        toggle.onClick = [this] {
            toggle.setToggleState(!toggle.getToggleState(), juce::dontSendNotification);
            if (!toggle.getToggleState())
                editing = false;
            panel.refill(-1, true);
        };
        menu.onClick = [this] {
            juce::PopupMenu popup;
            popup.addItem("Tag Editor", true, editing, [safe = SafePointer<BrowserPanel>(&panel)] {
                if (safe) {
                    auto &view = *safe->tags_;
                    view.editing = !view.editing;
                    view.toggle.setToggleState(true, juce::dontSendNotification);
                    safe->refill(-1, true);
                }
            });
            if (panel.onContextMenu)
                panel.onContextMenu(std::move(popup), menu.getScreenPosition());
            else
                popup.showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(&menu));
        };
        clear.onClick = [this] { active().clear(); panel.refill(); };
        save.onClick = [this] { panel.addUserLabel(); };
        add.onReturnKey = [this] {
            const auto tag = add.getText().trim();
            if (tag.isNotEmpty() && assign(tag.toStdString(), true))
                add.clear();
        };
        add.onEscapeKey = [this] { add.clear(); };
    }
    TagSet &active() { return byLabel[panel.labelKey(panel.selected_)]; }
    const LibraryFile *selection() const {
        const auto row = panel.list.getLastRowSelected();
        if (row < 0 || row >= static_cast<int>(panel.rows_.size()))
            return nullptr;
        return panel.rows_[static_cast<std::size_t>(row)].file;
    }
    bool assign(const std::string &tag, bool enabled) {
        const auto *file = selection();
        if (!panel.editFileTag || !file || file->indexedPath.empty()) {
            panel.root_.say("Select a file in an indexed folder.");
            return false;
        }
        panel.editFileTag(*file, tag, enabled);
        return true;
    }
    void click(const std::string &tag, bool multiple) {
        if (editing) {
            assign(tag, !carries(selection(), tag));
            return;
        }
        auto &picked = active();
        if (!picked.erase(tag)) {
            if (!multiple)
                std::erase_if(picked, [&](const std::string &other) { return groupOf(tag) == groupOf(other); });
            picked.insert(tag);
        }
        panel.refill();
    }
    int layout(int width, int height) {
        if (layingOut)
            return viewport.isVisible() ? viewport.getHeight() : 0;
        const juce::ScopedValueSetter guard(layingOut, true);
        const int x = panel.search.getRight();
        toggle.setBounds(x, panel.search.getY(), 22, 21);
        menu.setBounds(x + 22, panel.search.getY(), 16, 21);
        menu.setEnabled(!panel.hotSwap_);
        toggle.setEnabled(!panel.hotSwap_);
        const auto &picked = active();
        const bool open = toggle.getToggleState() && !panel.hotSwap_ && height > 50;
        viewport.setVisible(open);
        if (!open)
            return 0;
        buttons.clear();
        headings.clear();
        const int right = std::max(60, width - viewport.getScrollBarThickness() - 3);
        int top = 2;
        auto choices = available;
        choices.insert(picked.begin(), picked.end());
        if (editing) {
            choices.insert(soundTags.begin(), soundTags.end());
            choices.insert(character.begin(), character.end());
            choices.insert("Drums");
        }
        for (const auto *group : {"Sounds", "Drums", "Character", "Tags"}) {
            int left = 2;
            bool started = false;
            for (const auto &tag : choices) {
                if (groupOf(tag) != group)
                    continue;
                if (!started) {
                    auto &heading = headings.emplace_back(std::make_unique<juce::Label>());
                    heading->setText(group, juce::dontSendNotification);
                    heading->setFont(look::font(look::fontField, true));
                    heading->setColour(juce::Label::textColourId, look::textDim);
                    heading->setBounds(0, top, right, 17);
                    body.addAndMakeVisible(*heading);
                    top += 18;
                    started = true;
                }
                const auto caption = juce::String::fromUTF8(tag.c_str());
                auto &button = buttons.emplace_back(std::make_unique<TagButton>(caption));
                const int span = std::clamp(button->getBestWidthForHeight(19), 35, right - 2);
                if (left + span > right) {
                    top += 21;
                    left = 2;
                }
                button->setBounds(left, top, span, 19);
                left += span + 3;
                button->setToggleState(editing ? carries(selection(), tag) : picked.contains(tag), juce::dontSendNotification);
                button->setEnabled(editing ? selection() != nullptr : picked.contains(tag) || possible.contains(tag));
                button->onClick = [this, tag] { click(tag, false); };
                button->multiple = [this, tag] { click(tag, true); };
                body.addAndMakeVisible(*button);
            }
            if (started)
                top += 22;
        }
        add.setVisible(editing);
        if (editing) {
            add.setBounds(2, top, right - 3, 20);
            top += 22;
        }
        const int n = static_cast<int>(picked.size());
        const bool results = n > 0 || !panel.search.isEmpty();
        count.setVisible(results);
        clear.setVisible(n > 0);
        save.setVisible(results);
        if (results) {
            const int labelWidth = std::min(68, right / 2), clearWidth = n ? 44 : 0;
            count.setText(juce::String("Results  ") + juce::String(n) + (n == 1 ? " Filter" : " Filters"),
                          juce::dontSendNotification);
            if (right < 208) {
                count.setBounds(0, top, right, 19);
                top += 20;
            } else {
                count.setBounds(0, top, right - labelWidth - clearWidth, 19);
            }
            clear.setBounds(std::max(0, right - labelWidth - clearWidth), top, std::min(clearWidth, right - labelWidth), 19);
            save.setBounds(right - labelWidth, top, labelWidth, 19);
            top += 22;
        }
        const int extent = std::min(std::max(22, top), height / 2);
        body.setSize(right, top);
        viewport.setBounds(panel.contentArea_.getX(), panel.contentArea_.getY(), width, extent);
        return extent;
    }
};

void BrowserPanel::initialiseTags() { tags_ = std::make_shared<TagView>(*this); }
int BrowserPanel::filterHeight(int width, int height) {
    return tags_ ? tags_->layout(width, height) : 0;
}
void BrowserPanel::updateTags() {
    if (tags_ && !tags_->layingOut && (tags_->toggle.getToggleState() || tags_->viewport.isVisible())) {
        resized();
        repaint();
    }
}
bool BrowserPanel::hasTagFilters() const {
    return tags_ && !hotSwap_ && !tags_->active().empty();
}
bool BrowserPanel::tagPanelOpen() const {
    return tags_ && !hotSwap_ && tags_->toggle.getToggleState();
}
std::string BrowserPanel::memberKey(const Row &row) {
    if (row.file)
        return "file:" + media::pathUtf8(row.file->path.lexically_normal());
    if (row.savedPreset)
        return "preset:" + media::pathUtf8(row.savedPreset->path);
    return favoriteKey(row);
}
void BrowserPanel::filterRows() {
    if (!tags_ || hotSwap_ || selected_ < 0)
        return;
    auto &view = *tags_;
    view.available.clear();
    view.possible.clear();
    const auto &selected = sidebar_[static_cast<std::size_t>(selected_)];
    const auto &picked = view.active();
    const bool custom = !selected.userLabel.empty();
    if (custom)
        std::erase_if(rows_, [&](const Row &row) { return !selected.members.contains(memberKey(row)); });
    if (view.toggle.getToggleState()) {
        // A different tag in the same group can replace the current one.
        // Other groups constrain the choices. Ctrl-click still requires both.
        for (const auto &row : rows_)
            if (row.file)
                for (const auto &tag : row.file->tags) {
                    view.available.insert(tag);
                    if (std::ranges::all_of(picked, [&](const auto &choice) {
                            return groupOf(choice) == groupOf(tag) || carries(row.file, choice);
                        }))
                        view.possible.insert(tag);
                }
    }
    if (!picked.empty())
        std::erase_if(rows_, [&](const Row &row) {
            return !std::ranges::all_of(picked, [&](const auto &tag) { return carries(row.file, tag); });
        });
    if (custom || !picked.empty()) {
        shown_.clear();
        for (const auto &row : rows_)
            if (row.file)
                shown_.push_back(row.file);
        if (rows_.empty())
            rows_.push_back({nullptr, nullptr, "No Results"});
    }
}
void BrowserPanel::addUserLabel() {
    std::set<std::string> members;
    for (const auto &row : rows_)
        if (auto key = memberKey(row); !key.empty())
            members.insert(std::move(key));
    if (members.empty())
        return;
    auto title = search.getText().trim();
    for (const auto &tag : tags_->active())
        title = (title + " " + juce::String::fromUTF8(tag.c_str())).trim();
    if (title.isEmpty())
        return;
    const auto key = "label:user:" + std::to_string(juce::Time::currentTimeMillis()) + ":" +
                     juce::Uuid().toString().toStdString();
    const int index = insertUserLabel(key, title, std::move(members));
    saveLabel(index);
    search.setText({}, false);
    syncSearchClearButton();
    choose(index);
    beginLabelRename(index);
}
void BrowserPanel::removeUserLabel(const std::string &key) {
    const int index = findLabel(key);
    if (index < 0 || sidebar_[static_cast<std::size_t>(index)].userLabel.empty())
        return;
    endLabelRename(false);
    if (selected_ == index)
        choose(findLabel("label:All"));
    if (selected_ > index)
        --selected_;
    sidebar_.erase(sidebar_.begin() + index);
    --baseEntries_;
    tags_->byLabel.erase(key);
    if (labelSettings_) {
        auto labels = labelSettings_->get(settings::kBrowserLabelsKey);
        labels.erase(key);
        std::string error;
        if (!labelSettings_->set(settings::kBrowserLabelsKey, labels, {}, error) || !labelSettings_->save(error))
            root_.say(std::move(error));
    }
    setSidebarScroll(sidebarScroll_);
    repaint();
}
} // namespace adi::ui
