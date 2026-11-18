// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ui_look.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <vector>

namespace adi::ui {
// Keeps the row target and allowed actions captured by the menu builder while the user filters.
class StackAddPicker final : public juce::Component, private juce::ListBoxModel, private juce::KeyListener {
  public:
    explicit StackAddPicker(const juce::PopupMenu& source) {
        for (juce::PopupMenu::MenuItemIterator it(source); it.next();) items_.push_back(it.getItem());
        search_.setTitle("Search devices and Mix View tools");
        search_.setTextToShowWhenEmpty("Search tools, devices and plug-ins", look::textDim);
        search_.onTextChange = [this] { filter(); };
        search_.onReturnKey = [this] { choose(list_.getSelectedRow()); };
        search_.onEscapeKey = [this] { close(); };
        search_.addKeyListener(this);
        addAndMakeVisible(search_);
        list_.setModel(this); list_.setRowHeight(24);
        addAndMakeVisible(list_);
        filter();
        setSize(295, 326);
    }
    ~StackAddPicker() override { search_.removeKeyListener(this); list_.setModel(nullptr); }
    void focusSearch() { search_.grabKeyboardFocus(); }
    void resized() override {
        auto area = getLocalBounds().reduced(5);
        search_.setBounds(area.removeFromTop(27));
        area.removeFromTop(4);
        list_.setBounds(area);
    }
  private:
    juce::TextEditor search_;
    juce::ListBox list_;
    std::vector<juce::PopupMenu::Item> items_;
    std::vector<int> visible_;
    int getNumRows() override { return static_cast<int>(visible_.size()); }
    const juce::PopupMenu::Item* row(int i) const {
        return juce::isPositiveAndBelow(i,static_cast<int>(visible_.size())) ? &items_[visible_[i]] : nullptr;
    }
    void filter() {
        visible_.clear();
        auto query = search_.getText().trim();
        int section = -1;
        for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
            const auto& item = items_[i];
            if (item.isSectionHeader) { section = i; continue; }
            if (!item.text.containsIgnoreCase(query) && query.isNotEmpty()) continue;
            if (section != -1) { visible_.push_back(section); section = -1; }
            visible_.push_back(i);
        }
        list_.updateContent();
        list_.deselectAllRows();
        move(1);
        list_.repaint();
    }
    void move(int step) {
        int i = list_.getSelectedRow();
        if (i < 0 && step < 0) i = getNumRows();
        for (i += step; i >= 0 && i < getNumRows(); i += step) {
            const auto* item = row(i);
            if (item->isSectionHeader || !item->isEnabled) continue;
            list_.selectRow(i);
            list_.scrollToEnsureRowIsOnscreen(i);
            break;
        }
    }
    void paintListBoxItem(int i, juce::Graphics& g, int w, int h, bool selected) override {
        const auto* item = row(i);
        if (!item) return;
        if (selected && item->isEnabled && !item->isSectionHeader) g.fillAll(look::field);
        g.setColour(item->isSectionHeader ? look::accent : item->isEnabled ? look::text : look::textDim);
        g.setFont(look::font(item->isSectionHeader ? 11.f : 13.f, item->isSectionHeader));
        g.drawText(item->text,item->isSectionHeader ? 5 : 14,0,w-30,h,juce::Justification::centredLeft);
        if (item->isTicked) {
            auto tick = getLookAndFeel().getTickShape(10.f);
            tick.applyTransform(tick.getTransformToScaleToFit(static_cast<float>(w-18),5.f,12.f,13.f,true));
            g.fillPath(tick);
        }
    }
    void listBoxItemClicked(int i, const juce::MouseEvent&) override { choose(i); }
    void returnKeyPressed(int i) override { choose(i); }
    bool keyPressed(const juce::KeyPress& key, juce::Component*) override {
        if (key.getKeyCode() == juce::KeyPress::upKey) { move(-1); return true; }
        if (key.getKeyCode() == juce::KeyPress::downKey) { move(1); return true; }
        return false;
    }
    void close() { if (auto* box = findParentComponentOfClass<juce::CallOutBox>()) box->dismiss(); }
    void choose(int i) {
        const auto* item = row(i);
        if (!item || !item->isEnabled || item->isSectionHeader || !item->action) return;
        auto action = item->action;
        close();
        action();
    }
};
} // namespace adi::ui
