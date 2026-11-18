// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_mix_analysers.hpp"
#include "ui_look.hpp"
#include "adi/ui/snapshot_reader.hpp"

namespace adi::ui {
namespace {
using Mode = SharedSpectrumView::Mode;
constexpr std::array modes{Mode::Spectrogram, Mode::Spectrum, Mode::ClassicScope, Mode::Phase, Mode::Meters};

class MeasurementRow final : public juce::Component {
  public:
    MeasurementRow() {
        name.setJustificationType(juce::Justification::centredLeft);
        name.setFont(look::font(look::fontSmall)); addAndMakeVisible(name);
        view.setMode(Mode::ChannelReadout); addAndMakeVisible(view);
    }
    static int nameWidth(int width) { return std::min(look::mixAnalyserChannelNameWidth, width / 4); }
    void resized() override {
        auto area = getLocalBounds();
        name.setBounds(area.removeFromLeft(nameWidth(area.getWidth())));
        view.setBounds(area);
    }
    juce::Label name;
    SharedSpectrumView view;
};
}

MixInfoAnalyser::MixInfoAnalyser() {
    setTitle("Info analyser");
    modeBox.setTitle("Info analyser display");
    modeBox.addItemList({"Spectrogram", "Spectrum"}, 1);
    modeBox.setSelectedId(1, juce::dontSendNotification);
    modeBox.onChange = [this] { preview.setMode(modeBox.getSelectedId() == 2 ? Mode::Spectrum : Mode::Spectrogram); };
    preview.setMode(Mode::Spectrogram);
    preview.setOpenAction([this] { if (onOpen) onOpen(); });
    addAndMakeVisible(preview); addAndMakeVisible(modeBox);
}
void MixInfoAnalyser::resized() {
    auto r = getLocalBounds();
    modeBox.setBounds(r.removeFromBottom(std::min(look::mixAnalyserInfoControlHeight, r.getHeight() / 3)));
    preview.setBounds(r);
}
void MixInfoAnalyser::setAppearance(look::Appearance next) {
    if (appearance_ == next) return;
    const bool layoutChanged = next.density != appearance_.density;
    appearance_ = next;
    if (layoutChanged) resized();
    repaint();
}
void MixInfoAnalyser::frame(const std::shared_ptr<SharedAnalysis> &broker, std::int64_t track,
                            const SharedSpectrumView &settings) {
    if (!isShowing()) return;
    preview.setSource(settings.point());
    preview.setChannel(settings.channel());
    preview.setPalette(settings.palette(), settings.paletteReversed());
    preview.setSpectrumSlope(settings.spectrumSlope());
    preview.setSpectrumLook(settings.spectrumLook());
    preview.present(broker, track); preview.frame();
}

class ChannelAnalysisTable final : public juce::Component, private juce::ListBoxModel {
  public:
    explicit ChannelAnalysisTable(MixAnalysers &owner) : owner_(owner), list_("Channel measurements", this) {
        list_.setRowHeight(look::mixAnalyserMeasurementHeight);
        list_.setColour(juce::ListBox::backgroundColourId, look::display);
        addAndMakeVisible(list_);
    }
    ~ChannelAnalysisTable() override { list_.setModel(nullptr); }
    void refresh() { list_.updateContent(); repaint(); }
    void appearanceChanged(bool layoutChanged) {
        list_.setColour(juce::ListBox::backgroundColourId, look::display);
        if (layoutChanged) {
            list_.setRowHeight(look::mixAnalyserMeasurementHeight);
            forVisible([](MeasurementRow &row, std::int64_t) { row.name.setFont(look::font(look::fontSmall)); });
            resized();
        }
        repaint();
    }
    void resized() override {
        const int headerHeight = titleHeight() + look::fieldHeight + juce::roundToInt(look::hairline);
        list_.setBounds(getLocalBounds().withTrimmedTop(headerHeight));
    }
    void paint(juce::Graphics &g) override {
        g.fillAll(look::display); g.setColour(look::textOnBand); g.setFont(look::font(look::fontLabel, true));
        const auto title = getLocalBounds().withHeight(titleHeight()).reduced(juce::roundToInt(look::radiusThumb), 0);
        g.drawText("Channel analysis / latest window", title, juce::Justification::centredLeft, true);
        const int width = list_.getVisibleRowWidth();
        auto labels = juce::Rectangle<int>(0, titleHeight(), width, look::fieldHeight);
        g.setFont(look::font(look::fontMicro)); g.setColour(look::textDim);
        g.drawText("Channel", labels.removeFromLeft(MeasurementRow::nameWidth(width)), juce::Justification::centredLeft);
        constexpr std::array titles{"Peak dBFS", "Crest dB", "Side %", "Corr.", "Clips", "M LUFS"};
        for (int i = 0; i < static_cast<int>(titles.size()); ++i) {
            const int x = i * labels.getWidth() / 6, end = (i + 1) * labels.getWidth() / 6;
            g.drawText(titles[static_cast<std::size_t>(i)], labels.withX(labels.getX() + x).withWidth(end-x),
                       juce::Justification::centredLeft, true);
        }
    }
    void suspend(bool value) {
        forVisible([&](MeasurementRow &row, std::int64_t) { row.view.suspend(value); });
    }
    void frame(const std::shared_ptr<SharedAnalysis> &broker) {
        forVisible([&](MeasurementRow &row, std::int64_t id) {
            row.view.setMainMeterSource(mainMeter.lock());
            row.view.present(broker, id);
            row.view.frame();
        });
    }
    std::weak_ptr<const MainMeterSource> mainMeter;
  private:
    static int titleHeight() noexcept { return juce::roundToInt(look::fontTitle); }
    template<class Fn> void forVisible(Fn visitor) {
        const int first = std::max(0, list_.getViewport()->getViewPositionY() / list_.getRowHeight());
        const int last = std::min(getNumRows(), first + list_.getNumRowsOnScreen() + 2);
        for (int i = first; i < last; ++i)
            if (auto *row = dynamic_cast<MeasurementRow *>(list_.getComponentForRowNumber(i)))
                visitor(*row, owner_.channels_[static_cast<std::size_t>(i)].id);
    }
    int getNumRows() override { return static_cast<int>(owner_.channels_.size()); }
    void paintListBoxItem(int, juce::Graphics &, int, int, bool) override {}
    juce::Component *refreshComponentForRow(int i, bool, juce::Component *existing) override {
        std::unique_ptr<MeasurementRow> row(static_cast<MeasurementRow *>(existing));
        if (i < 0 || i >= getNumRows()) return nullptr;
        if (!row) row = std::make_unique<MeasurementRow>();
        const auto &channel = owner_.channels_[static_cast<std::size_t>(i)];
        if (row->view.track() != channel.id) row->view.present({}, 0);
        row->name.setFont(look::font(look::fontSmall));
        row->name.setText(juce::String::fromUTF8(channel.name.c_str()), juce::dontSendNotification);
        row->view.suspend(owner_.suspended_);
        return row.release();
    }
    MixAnalysers &owner_;
    juce::ListBox list_;
};

MixAnalysers::MixAnalysers() {
    table_ = std::make_unique<ChannelAnalysisTable>(*this); addChildComponent(*table_);
    pageBox.addItemList({"All", "Spectrogram", "Spectrum", "Scope", "Phase", "Loudness", "Analysis"}, 1);
    pageBox.setTitle("Analyser page"); sourceBox.setTitle("Analyser source");
    sourceBox.addItemList({"Main", "Follow selection"}, 1); sourceBox.setSelectedId(1, juce::dontSendNotification);
    pageBox.onChange = [this] { if (pageBox.getSelectedId() > 0) setPage(static_cast<Page>(pageBox.getSelectedId()-1)); };
    sourceBox.onChange = [this] {
        const auto choice = sourceBox.getSelectedId();
        if (choice <= 0) return;
        if (choice <= 2) { follow_ = choice == 2; fixedId_ = 0; return; }
        const auto item = std::ranges::find(channels_, choice, &Channel::menuId);
        if (item != channels_.end()) { follow_ = false; fixedId_ = item->id; }
    };
    addAndMakeVisible(pageBox); addAndMakeVisible(sourceBox); addChildComponent(detail);
    detail.usePageSource(true);
    for (std::size_t i = 0; i < tiles_.size(); ++i) { tiles_[i].setMode(modes[i]); addChildComponent(tiles_[i]); }
    setPage(Page::All);
}
MixAnalysers::~MixAnalysers() { table_.reset(); }
void MixAnalysers::setPage(Page page) {
    if (page < Page::All || page > Page::Analysis) return;
    page_ = page;
    pageBox.setSelectedId(static_cast<int>(page) + 1, juce::dontSendNotification);
    const bool all = page == Page::All;
    const bool one = !all && page != Page::Analysis;
    sourceBox.setVisible(page != Page::Analysis);
    for (auto &tile : tiles_) tile.setVisible(all);
    table_->setVisible(all || !one);
    detail.setVisible(one);
    if (one) {
        const auto primary = modes[static_cast<std::size_t>(page)-1];
        for (int i = 0; i < detail.modeBox.getNumItems(); ++i) {
            const int id = detail.modeBox.getItemId(i);
            const auto mode = static_cast<Mode>(id - 1);
            const bool alternate = (page == Page::Spectrum && (mode == Mode::SpectrumAverage || mode == Mode::Compare)) ||
                                   (page == Page::Scope && mode == Mode::Scope) ||
                                   (page == Page::Loudness && mode == Mode::StereoEnvelope);
            detail.modeBox.setItemEnabled(id, primary == mode || alternate);
        }
        detail.setMode(primary);
    }
    resized();
}
std::int64_t MixAnalysers::target(std::int64_t main, std::int64_t selected) const noexcept {
    return fixedId_ ? fixedId_ : follow_ ? selected : main;
}
void MixAnalysers::refreshChannels(const SnapshotReader &reader) {
    if (lastSeq_ == reader.seq() && snapshot_ == reader.get()) return;
    snapshot_ = reader.get();
    lastSeq_ = reader.seq();
    const auto &tracks = reader.tracks();
    if (tracks.size() == channels_.size() && std::equal(tracks.begin(), tracks.end(), channels_.begin(),
        [](const auto &track, const Channel &item) { return track->id == item.id && track->name == item.name; })) return;
    auto previous = std::move(channels_);
    channels_.clear();
    channels_.reserve(tracks.size());
    std::ranges::sort(previous, {}, &Channel::id);
    sourceBox.clear(juce::dontSendNotification); sourceBox.addItemList({"Main", "Follow selection"}, 1);
    int choice = follow_ ? 2 : 1;
    for (const auto &track : tracks) {
        const auto old = std::ranges::lower_bound(previous, track->id, {}, &Channel::id);
        const int item = old != previous.end() && old->id == track->id ? old->menuId : nextMenuId_++;
        channels_.push_back({track->id, track->name, item});
        if (track->kind == "master") continue;
        const auto label = track->name.empty() ? "Channel " + juce::String(static_cast<juce::int64>(track->id)) : juce::String::fromUTF8(track->name.c_str());
        sourceBox.addItem(label, item);
        if (fixedId_ == track->id) choice = item;
    }
    if (fixedId_ && choice == 1) {
        choice = std::numeric_limits<int>::max(); sourceBox.addItem("Channel unavailable", choice); sourceBox.setItemEnabled(choice, false);
    }
    sourceBox.setSelectedId(choice, juce::dontSendNotification);
    table_->refresh();
}
void MixAnalysers::frame(const std::shared_ptr<SharedAnalysis> &broker, const SnapshotReader &reader,
                         std::int64_t main, std::int64_t selected) {
    if (!isShowing() || suspended_) return;
    if (owner_.lock() != broker) {
        fixedId_ = 0; lastSeq_ = std::numeric_limits<std::uint64_t>::max();
        sourceBox.setSelectedId(follow_ ? 2 : 1, juce::dontSendNotification);
        owner_ = broker;
    }
    refreshChannels(reader);
    const auto source = target(main, selected);
    const auto valid = reader.findTrack(source) ? source : 0;
    if (page_ == Page::All) for (auto &tile : tiles_) {
        tile.setSource(detail.point()); tile.setChannel(detail.view.channel());
        tile.setPalette(detail.view.palette(), detail.view.paletteReversed());
        tile.setSpectrumSlope(detail.view.spectrumSlope());
        tile.setSpectrumLook(detail.view.spectrumLook());
        if (tile.mode() == Mode::ClassicScope) tile.setClassicControls(detail.view.classicControls());
        tile.present(broker, valid); tile.frame();
    }
    if (table_->isVisible()) table_->frame(broker);
    if (detail.isVisible()) {
        const bool comparison = detail.mode() == Mode::Compare;
        const auto *named = comparison ? reader.findTrack(selected) : nullptr;
        detail.frame(broker, comparison ? main : valid, comparison ? selected : valid, named ? named->name : std::string_view{});
    }
}
void MixAnalysers::suspend(bool value) {
    suspended_ = value; detail.suspend(value); table_->suspend(value);
    for (auto &tile : tiles_) tile.suspend(value);
}
void MixAnalysers::setMainMeterSource(const std::shared_ptr<const MainMeterSource> &source) {
    detail.view.setMainMeterSource(source); table_->mainMeter = source;
    for (auto &tile : tiles_) tile.setMainMeterSource(source);
}
void MixAnalysers::setAppearance(look::Appearance next) {
    if (appearance_ == next) return;
    const bool layoutChanged = next.density != appearance_.density;
    appearance_ = next;
    table_->appearanceChanged(layoutChanged);
    if (layoutChanged) resized();
    repaint();
}
void MixAnalysers::resized() {
    auto area = getLocalBounds();
    const int hairline = juce::roundToInt(look::hairline);
    auto top = area.removeFromTop(std::min(look::mixAnalyserControlHeight, area.getHeight()));
    pageBox.setBounds(top.removeFromLeft(std::min(look::mixAnalyserPageWidth, getWidth()/2)).reduced(hairline));
    sourceBox.setBounds(top.removeFromLeft(std::min(look::mixAnalyserSourceWidth, top.getWidth())).reduced(hairline));
    if (page_ != Page::All) {
        if (page_ == Page::Analysis) table_->setBounds(area); else detail.setBounds(area);
        return;
    }
    const int cols = area.getWidth() >= look::mixAnalyserWideGridWidth ? 3 : 2, rows = 6 / cols;
    for (int i = 0; i < 6; ++i) {
        const int col = i % cols, row = i / cols;
        const int x = area.getWidth()*col/cols, y = area.getHeight()*row/rows;
        auto cell = juce::Rectangle<int>(x, area.getY()+y, area.getWidth()*(col+1)/cols-x, area.getHeight()*(row+1)/rows-y).reduced(hairline);
        if (i == 5) table_->setBounds(cell); else tiles_[static_cast<std::size_t>(i)].setBounds(cell);
    }
}
}
