// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/ui/track_order.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <optional>

namespace adi::ui {
class AdiRootComponent;

class MixChannelList final : public juce::Component, private juce::ListBoxModel {
  public:
    explicit MixChannelList(AdiRootComponent &);
    ~MixChannelList() override;
    void frame(const SnapshotReader &);
    void resized() override;
    juce::TextEditor search;
    juce::ComboBox show;
    juce::TextButton refresh{"Refresh"};
    juce::ListBox list;
    std::function<void(std::int64_t)> onChoose;
    std::function<void(std::optional<std::vector<std::int64_t>>)> onFilter;
    std::int64_t trackAt(int row) const;
    const auto& filterMembership() const noexcept { return membership_; }

  private:
    struct Entry {
        std::int64_t id{}, parent{};
        juce::String name;
        juce::Colour colour;
        int depth{}, level{};
        bool group{};
    };
    int getNumRows() override;
    void paintListBoxItem(int, juce::Graphics &, int, int, bool) override;
    void selectedRowsChanged(int) override;
    void chooseFilter();
    void rebuildList();
    void syncSelection();
    int level(const Entry &) const;
    AdiRootComponent &root_;
    TrackOrder order_;
    std::vector<TrackRow> tree_;
    std::vector<Entry> entries_;
    std::vector<size_t> rows_;
    std::vector<std::int64_t> groups_;
    std::optional<std::vector<std::int64_t>> membership_;
    std::int64_t group_{}, selected_{};
    std::uint64_t generation_{};
    const void *snapshot_{};
    bool syncing_{};
};
} // namespace adi::ui
