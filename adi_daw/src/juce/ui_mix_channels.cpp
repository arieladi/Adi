// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_mix_channels.hpp"
#include "adi/engine/mixer.hpp"
#include "ui_look.hpp"
#include "ui_shell.hpp"
#include <cmath>

namespace adi::ui {
namespace {
constexpr int all = 1, sounding = 2, firstGroup = 3;
constexpr float soundingFloor = 0.001f; // -60 dBFS post-fader peak
int levelPixels() noexcept { return look::fieldHeight + look::gap; }
} // namespace
MixChannelList::MixChannelList(AdiRootComponent &root) : root_(root) {
    setTitle("Mix View channels");
    search.setTitle("Find channel");
    search.setTextToShowWhenEmpty("Find channel", look::textDim);
    search.onTextChange = [this] { rebuildList(); };
    show.setTitle("Show channels");
    show.addItem("All channels", all);
    show.addItem("Sounding now", sounding);
    show.setSelectedId(all, juce::dontSendNotification);
    show.onChange = [this] { chooseFilter(); };
    refresh.setTitle("Refresh sounding channels");
    refresh.onClick = [this] { chooseFilter(); };
    list.setTitle("Channel list");
    list.setModel(this);
    list.setRowHeight(look::fieldHeight + look::border / 2);
    list.setColour(juce::ListBox::backgroundColourId, look::panel);
    for (juce::Component *c : std::array<juce::Component *, 4>{&search, &list, &show, &refresh})
        addAndMakeVisible(*c);
    refresh.setVisible(false);
}
MixChannelList::~MixChannelList() { list.setModel(nullptr); }
int MixChannelList::getNumRows() { return static_cast<int>(rows_.size()); }
std::int64_t MixChannelList::trackAt(int row) const {
    if (row < 0 || static_cast<size_t>(row) >= rows_.size())
        return 0;
    return entries_[rows_[static_cast<size_t>(row)]].id;
}
void MixChannelList::syncSelection() {
    const juce::ScopedValueSetter<bool> guard(syncing_, true);
    const auto it =
        std::find_if(rows_.begin(), rows_.end(), [this](size_t i) { return entries_[i].id == selected_; });
    if (it == rows_.end())
        list.deselectAllRows();
    else
        list.selectRow(static_cast<int>(it - rows_.begin()), true);
}
void MixChannelList::selectedRowsChanged(int row) {
    const auto id = trackAt(row);
    if (!syncing_ && id && onChoose)
        onChoose(id);
}
void MixChannelList::rebuildList() {
    rows_.clear();
    const auto query = search.getText().trim();
    for (size_t i = 0; i < entries_.size(); ++i) {
        const auto &e = entries_[i];
        if (membership_ && !std::binary_search(membership_->begin(), membership_->end(), e.id))
            continue;
        if (query.isNotEmpty() && !e.name.containsIgnoreCase(query))
            continue;
        rows_.push_back(i);
    }
    const juce::ScopedValueSetter<bool> guard(syncing_, true);
    list.updateContent();
    syncSelection();
    list.repaint();
}
void MixChannelList::chooseFilter() {
    const auto id = show.getSelectedId();
    membership_.reset();
    group_ = 0;
    if (id == sounding) {
        membership_.emplace();
        for (const auto &e : entries_) {
            const auto *meter = root_.mixer.meter ? root_.mixer.meter(e.id) : nullptr;
            if (meter && meter->peak.load(std::memory_order_relaxed) >= soundingFloor)
                membership_->push_back(e.id);
        }
    } else if (id >= firstGroup && static_cast<size_t>(id - firstGroup) < groups_.size()) {
        group_ = groups_[static_cast<size_t>(id - firstGroup)];
        membership_.emplace();
        int depth = -1;
        for (const auto &e : entries_) {
            if (e.id == group_)
                depth = e.depth;
            else if (depth >= 0 && e.depth <= depth)
                break;
            if (depth >= 0)
                membership_->push_back(e.id);
        }
    }
    if (membership_)
        std::sort(membership_->begin(), membership_->end());
    refresh.setVisible(id == sounding);
    resized();
    rebuildList();
    if (onFilter)
        onFilter(membership_);
}
int MixChannelList::level(const Entry &e) const {
    const auto *meter = root_.mixer.meter ? root_.mixer.meter(e.id) : nullptr;
    if (!meter)
        return 0;
    const float amplitude = meter->peak.load(std::memory_order_relaxed);
    const auto db = 20.f * std::log10(std::max(amplitude, soundingFloor));
    return juce::roundToInt(std::clamp((db + 60.f) / 60.f, 0.f, 1.f) * static_cast<float>(levelPixels()));
}
void MixChannelList::frame(const SnapshotReader &reader) {
    if (!isVisible())
        return;
    if (generation_ != root_.generation() || snapshot_ != reader.get()) {
        generation_ = root_.generation();
        snapshot_ = reader.get();
        rowsFromSnapshot(reader, tree_);
        order_.build(reader, tree_);
        entries_.clear();
        groups_.clear();
        const int previous = show.getSelectedId();
        show.clear(juce::dontSendNotification);
        show.addItem("All channels", all);
        show.addItem("Sounding now", sounding);
        int next = previous == sounding ? sounding : all;
        for (const auto &place : order_.places()) {
            const auto &track = *reader.tracks()[place.at];
            auto colour = track.color ? look::paletteColour(*track.color) : look::trackColour(place.at);
            entries_.push_back({place.id, place.parent, juce::String::fromUTF8(track.name.c_str()), colour,
                                static_cast<int>(place.depth), 0, place.group});
            if (place.group) {
                const int item = firstGroup + static_cast<int>(groups_.size());
                groups_.push_back(place.id);
                show.addItem(entries_.back().name.isEmpty() ? "Group " + juce::String(item - firstGroup + 1)
                                                            : entries_.back().name,
                             item);
                if (place.id == group_)
                    next = item;
            }
        }
        show.setSelectedId(next, juce::dontSendNotification);
        if (group_ != 0)
            chooseFilter();
        else
            rebuildList();
    }
    const auto selection = root_.arrangement.geometry.selection.track;
    if (selected_ != selection) {
        selected_ = selection;
        syncSelection();
    }
    // Only pull meters for rows that can actually appear. No FFT or sample tap is subscribed here.
    const int first = std::max(0, list.getRowContainingPosition(1, 1));
    const int last = std::min(getNumRows(), first + list.getHeight() / list.getRowHeight() + 2);
    for (int i = first; i < last; ++i) {
        auto &e = entries_[rows_[static_cast<size_t>(i)]];
        const int next = level(e);
        if (e.level != next) {
            e.level = next;
            list.repaintRow(i);
        }
    }
}
void MixChannelList::paintListBoxItem(int row, juce::Graphics &g, int w, int h, bool selected) {
    if (!trackAt(row))
        return;
    const auto &e = entries_[rows_[static_cast<size_t>(row)]];
    if (selected)
        g.fillAll(look::chooser);
    const int left = std::min(w / 4, look::gap + look::border * e.depth);
    const auto stripe = static_cast<int>(look::radiusThumb);
    g.setColour(e.colour);
    g.fillRoundedRectangle(static_cast<float>(left), static_cast<float>(look::border), static_cast<float>(stripe),
                           static_cast<float>(std::max(0, h - 2 * look::border)), look::hairline);
    g.setColour(look::text);
    g.setFont(look::font(look::fontBody, e.group));
    g.drawFittedText(e.name, left + stripe + look::border, 0,
                     std::max(0, w - left - levelPixels() - 2 * look::gap), h,
                     juce::Justification::centredLeft, 1);
    g.setColour(look::accent);
    g.fillRect(w - levelPixels() - look::border, h / 2, e.level, static_cast<int>(look::heavyLine));
}
void MixChannelList::resized() {
    auto r = getLocalBounds().reduced(look::gap);
    list.setColour(juce::ListBox::backgroundColourId, look::panel);
    list.setRowHeight(look::fieldHeight + look::border / 2);
    search.setTextToShowWhenEmpty("Find channel", look::textDim);
    search.setBounds(r.removeFromTop(look::fieldHeight + look::gap));
    r.removeFromTop(look::border / 2);
    if (refresh.isVisible())
        refresh.setBounds(r.removeFromBottom(look::fieldHeight + look::border));
    show.setBounds(r.removeFromBottom(look::fieldHeight + look::gap));
    list.setBounds(r);
}
} // namespace adi::ui
