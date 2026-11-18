// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ui_analysis.hpp"
#include "ui_look.hpp"
#include <array>

namespace adi::ui {
class SnapshotReader;
class ChannelAnalysisTable;

class MixInfoAnalyser final : public juce::Component {
  public:
    MixInfoAnalyser();
    void frame(const std::shared_ptr<SharedAnalysis> &, std::int64_t track, const SharedSpectrumView &settings);
    void setAppearance(look::Appearance);
    void resized() override;
    std::function<void()> onOpen;
    SharedSpectrumView preview;
    juce::ComboBox modeBox;
  private:
    look::Appearance appearance_ = look::appearance();
};

// Window-owned projections. The broker owns measurements, shared across all visible views.
class MixAnalysers final : public juce::Component {
  public:
    enum class Page { All, Spectrogram, Spectrum, Scope, Phase, Loudness, Analysis };
    MixAnalysers();
    ~MixAnalysers() override;
    void setPage(Page);
    Page page() const noexcept { return page_; }
    void frame(const std::shared_ptr<SharedAnalysis> &, const SnapshotReader &, std::int64_t main, std::int64_t selected);
    void suspend(bool);
    void setAppearance(look::Appearance);
    void resized() override;
    void setMainMeterSource(const std::shared_ptr<const MainMeterSource> &);
    std::int64_t target(std::int64_t main, std::int64_t selected) const noexcept;
    AnalysisPane detail;
    juce::ComboBox pageBox, sourceBox;
  private:
    struct Channel { std::int64_t id; std::string name; int menuId; };
    void refreshChannels(const SnapshotReader &);
    std::unique_ptr<ChannelAnalysisTable> table_;
    std::array<SharedSpectrumView, 5> tiles_;
    std::vector<Channel> channels_;
    const void* snapshot_{};
    std::uint64_t lastSeq_ = std::numeric_limits<std::uint64_t>::max();
    std::weak_ptr<SharedAnalysis> owner_;
    std::int64_t fixedId_ = 0;
    int nextMenuId_ = 3;
    bool follow_ = false, suspended_ = false;
    Page page_ = Page::All;
    look::Appearance appearance_ = look::appearance();
    friend class ChannelAnalysisTable;
};
}
