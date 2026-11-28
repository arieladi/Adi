// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/ui/session_view_layout.hpp"

#include <algorithm>

namespace adi::ui::session_view {

const Measures& sheetMeasures() noexcept {
    static const Measures measures{};
    return measures;
}

namespace {
int toInt(std::size_t n) noexcept { return static_cast<int>(n); }
} // namespace

void Layout::place(const Model& model, int viewWidth, int viewHeight, int mixerPart, int scroll, std::size_t first,
                   const Measures& sheet) {
    m_ = sheet;
    width_ = std::max(0, viewWidth);
    height_ = std::max(0, viewHeight);
    scenes_ = model.sceneCount();

    // Columns: the tracks (clips and groups) from the left in display order, the returns pinned at the
    // right before Main, in theirs.
    const auto count = model.columnCount();
    kinds_.assign(count, ColumnKind::Clips);
    columnX_.assign(count, 0);
    tracks_ = 0;
    std::size_t returns = 0;
    for (std::size_t c = 0; c < count; ++c) {
        kinds_[c] = model.column(c).kind;
        if (kinds_[c] == ColumnKind::Return)
            ++returns;
        else
            ++tracks_;
    }
    mainLeft_ = width_ - m_.margin - m_.mainWidth;
    returnsLeft_ = mainLeft_ - toInt(returns) * m_.columnPitch;
    const int trackRoom = std::max(0, returnsLeft_ - m_.margin);
    const int tracksWidth = toInt(tracks_) * m_.columnPitch;
    maxScrollX_ = std::max(0, tracksWidth - trackRoom);
    scrollX_ = std::clamp(scroll, 0, maxScrollX_);
    std::size_t t = 0, r = 0;
    for (std::size_t c = 0; c < count; ++c) {
        if (kinds_[c] == ColumnKind::Return)
            columnX_[c] = returnsLeft_ + toInt(r++) * m_.columnPitch;
        else
            columnX_[c] = m_.margin + toInt(t++) * m_.columnPitch - scrollX_;
    }
    tracksRight_ = m_.margin + tracksWidth - scrollX_;

    // Rows: the slot area from under the titles to the Track Status row; the mixer part below it.
    slotsTop_ = m_.titleTop + m_.titleHeight + m_.titleToSlots;
    const int drawnRow = m_.slotPitch - m_.slotGap;
    mixerHeight_ = std::clamp(mixerPart, 0, height_);
    if (mixerHeight_ > 0) {
        mixerTop_ = height_ - mixerHeight_;
        statusTop_ = mixerTop_ - m_.mixerGap - m_.slotPitch;
    } else {
        mixerTop_ = height_;
        statusTop_ = height_ - m_.margin - drawnRow;
    }
    statusTop_ = std::max(statusTop_, slotsTop_);
    rowsFitting_ = m_.slotPitch > 0 ? static_cast<std::size_t>((statusTop_ - slotsTop_) / m_.slotPitch) : 0;
    maxFirstRow_ = scenes_ > rowsFitting_ ? scenes_ - rowsFitting_ : 0;
    firstRow_ = std::min(first, maxFirstRow_);
    rowsShown_ = std::min(rowsFitting_, scenes_ - firstRow_);

    // The group bars: each group over its own title and those of what it holds at any depth.
    groupBars_.clear();
    for (std::size_t c = 0; c < count; ++c) {
        if (kinds_[c] != ColumnKind::Group)
            continue;
        int depth = 0;
        for (auto parent = model.column(c).parent; parent != 0;) {
            const auto at = model.columnOf(parent);
            if (!at)
                break;
            ++depth;
            parent = model.column(*at).parent;
        }
        std::size_t last = c;
        for (const auto held : model.heldColumns(c))
            last = std::max(last, held);
        // A group's nested groups and their returns are columns too; the run ends at the last one held.
        for (std::size_t k = c + 1; k < count; ++k) {
            if (kinds_[k] == ColumnKind::Return)
                continue;
            for (auto parent = model.column(k).parent; parent != 0;) {
                if (parent == model.column(c).track) {
                    last = std::max(last, k);
                    break;
                }
                const auto at = model.columnOf(parent);
                if (!at)
                    break;
                parent = model.column(*at).parent;
            }
        }
        const int x = columnX_[c];
        const int right = columnX_[last] + m_.columnPitch - m_.columnGap;
        const int top = m_.titleTop - m_.groupBarTop + depth * m_.groupBarStep;
        groupBars_.push_back({c, depth, {x, top, right - x, depth == 0 ? m_.groupBarHeight : m_.innerGroupBarHeight}});
    }
}

Box Layout::strip() const noexcept { return {0, m_.stripTop, width_, m_.stripHeight}; }
Box Layout::launchChooser() const noexcept {
    return {m_.launchChooserX, m_.stripTop + (m_.stripHeight - m_.launchChooserHeight) / 2, m_.launchChooserWidth,
            m_.launchChooserHeight};
}
Box Layout::followSwitch() const noexcept {
    return {m_.followSwitchX, m_.stripTop + (m_.stripHeight - m_.followSwitchHeight) / 2, m_.followSwitchWidth,
            m_.followSwitchHeight};
}
Box Layout::viewSwitch() const noexcept {
    return {width_ - m_.margin - m_.switchWidth, m_.stripTop, m_.switchWidth, m_.switchHeight};
}
Box Layout::switchHalf(MainView v) const noexcept {
    const auto s = viewSwitch();
    // The sheet: the Session half lit at the left (its columns), the Arrangement half at the right (its lanes).
    const int inset = (s.w - 2 * m_.switchHalf) / 2;
    return {v == MainView::Session ? s.x + inset : s.right() - inset - m_.switchHalf, s.y + 2, m_.switchHalf, s.h - 4};
}

Box Layout::column(std::size_t c) const noexcept {
    if (c >= columnX_.size())
        return {};
    return {columnX_[c], m_.titleTop, m_.columnPitch - m_.columnGap, statusTop_ + m_.slotPitch - m_.slotGap - m_.titleTop};
}
bool Layout::columnVisible(std::size_t c) const noexcept {
    if (c >= columnX_.size())
        return false;
    if (kinds_[c] == ColumnKind::Return)
        return columnX_[c] >= m_.margin;
    const auto area = trackArea();
    return columnX_[c] + m_.columnPitch - m_.columnGap > area.x && columnX_[c] < area.right();
}
Box Layout::trackArea() const noexcept {
    return {m_.margin, 0, std::max(0, returnsLeft_ - m_.margin), height_};
}
Box Layout::title(std::size_t c) const noexcept {
    const auto col = column(c);
    return {col.x, m_.titleTop, col.w, m_.titleHeight};
}

int Layout::rowY(std::size_t row) const noexcept {
    return slotsTop_ + toInt(row - firstRow_) * m_.slotPitch;
}
bool Layout::rowShown(std::size_t row) const noexcept { return row >= firstRow_ && row < firstRow_ + rowsShown_; }

Box Layout::slot(std::size_t c, std::size_t row) const noexcept {
    if (c >= kinds_.size() || kinds_[c] == ColumnKind::Return || !rowShown(row))
        return {};
    return {columnX_[c], rowY(row), m_.columnPitch - m_.columnGap, m_.slotPitch - m_.slotGap};
}
Box Layout::launchBlock(std::size_t c, std::size_t row) const noexcept {
    const auto s = slot(c, row);
    return s.empty() ? Box{} : Box{s.x, s.y, m_.launchBlock, s.h};
}
Box Layout::slotStop(std::size_t c, std::size_t row) const noexcept {
    const auto s = slot(c, row);
    if (s.empty())
        return {};
    return {s.x + m_.slotStopX, s.y + (s.h - m_.slotStopSize) / 2, m_.slotStopSize, m_.slotStopSize};
}
Box Layout::returnBody(std::size_t c) const noexcept {
    if (c >= kinds_.size() || kinds_[c] != ColumnKind::Return)
        return {};
    return {columnX_[c], slotsTop_, m_.columnPitch - m_.columnGap, toInt(rowsFitting_) * m_.slotPitch - m_.slotGap};
}
Box Layout::status(std::size_t c) const noexcept {
    if (c >= columnX_.size())
        return {};
    return {columnX_[c], statusTop_, m_.columnPitch - m_.columnGap, m_.slotPitch - m_.slotGap};
}
Box Layout::statusStop(std::size_t c) const noexcept {
    const auto s = status(c);
    if (s.empty() || kinds_[c] == ColumnKind::Return)
        return {};
    return {s.right() - m_.statusStopFromRight, s.y + m_.statusStopTop, m_.statusStopSize, m_.statusStopSize};
}

Box Layout::mainColumn() const noexcept {
    return {mainLeft_, m_.titleTop, m_.mainWidth, statusTop_ + m_.slotPitch - m_.slotGap - m_.titleTop};
}
Box Layout::mainTitle() const noexcept { return {mainLeft_, m_.titleTop, m_.mainWidth, m_.titleHeight}; }
Box Layout::scene(std::size_t row) const noexcept {
    if (!rowShown(row))
        return {};
    return {mainLeft_, rowY(row), m_.mainWidth, m_.slotPitch - m_.slotGap};
}
Box Layout::sceneLaunch(std::size_t row) const noexcept {
    const auto s = scene(row);
    return s.empty() ? Box{} : Box{s.x, s.y, m_.launchBlock, s.h};
}
Box Layout::mainStatus() const noexcept { return {mainLeft_, statusTop_, m_.mainWidth, m_.slotPitch - m_.slotGap}; }
Box Layout::stopAll() const noexcept {
    const auto s = mainStatus();
    return {s.x + m_.stopAllX, s.y + m_.statusStopTop, m_.statusStopSize, m_.statusStopSize};
}
Box Layout::backToArrangement() const noexcept {
    const auto s = mainStatus();
    return {s.right() - m_.backToArrangementFromRight, s.y, m_.backToArrangementSize, s.h};
}

Box Layout::dropArea() const noexcept {
    const int left = std::max(m_.margin, tracksRight_);
    return {left, m_.titleTop, std::max(0, returnsLeft_ - left), statusTop_ + m_.slotPitch - m_.slotGap - m_.titleTop};
}
Box Layout::slotArea() const noexcept {
    return {m_.margin, slotsTop_, std::max(0, width_ - 2 * m_.margin), std::max(0, statusTop_ - slotsTop_)};
}

Hit Layout::hit(int x, int y) const noexcept {
    if (switchHalf(MainView::Session).contains(x, y))
        return {Part::SwitchSession};
    if (switchHalf(MainView::Arrangement).contains(x, y))
        return {Part::SwitchArrangement};
    if (launchChooser().contains(x, y))
        return {Part::LaunchQuantization};
    if (followSwitch().contains(x, y))
        return {Part::FollowActions};

    // Main and the scenes.
    if (mainColumn().contains(x, y)) {
        if (mainTitle().contains(x, y))
            return {Part::MainTitle};
        if (stopAll().contains(x, y))
            return {Part::StopAll};
        if (backToArrangement().contains(x, y))
            return {Part::BackToArrangement};
        if (mainStatus().contains(x, y))
            return {Part::MainStatus};
        for (std::size_t r = firstRow_; r < firstRow_ + rowsShown_; ++r) {
            if (sceneLaunch(r).contains(x, y))
                return {Part::SceneLaunch, 0, r};
            if (scene(r).contains(x, y))
                return {Part::Scene, 0, r};
        }
        return {Part::Grid};
    }

    // The columns: returns first (pinned over anything scrolled beneath), then the scrolled tracks
    // inside their area.
    const bool inTracks = trackArea().contains(x, y);
    for (std::size_t c = 0; c < columnX_.size(); ++c) {
        const bool ret = kinds_[c] == ColumnKind::Return;
        if (!ret && !inTracks)
            continue;
        if (!column(c).contains(x, y))
            continue;
        if (title(c).contains(x, y))
            return {Part::Title, c};
        if (statusStop(c).contains(x, y))
            return {Part::StatusStop, c};
        if (status(c).contains(x, y))
            return {Part::Status, c};
        if (ret)
            return {Part::Grid, c};
        for (std::size_t r = firstRow_; r < firstRow_ + rowsShown_; ++r) {
            if (launchBlock(c, r).contains(x, y))
                return {Part::SlotLaunch, c, r};
            if (slot(c, r).contains(x, y))
                return {Part::Slot, c, r};
        }
        return {Part::Grid, c};
    }
    if (dropArea().contains(x, y))
        return {Part::DropArea};
    return {};
}

int Layout::scrollXToShow(std::size_t c) const noexcept {
    if (c >= columnX_.size() || kinds_[c] == ColumnKind::Return)
        return scrollX_;
    const int unscrolled = columnX_[c] + scrollX_;
    const auto area = trackArea();
    const int w = m_.columnPitch - m_.columnGap;
    int s = scrollX_;
    if (unscrolled - s < area.x)
        s = unscrolled - area.x;
    else if (unscrolled - s + w > area.right())
        s = unscrolled + w - area.right();
    return std::clamp(s, 0, maxScrollX_);
}
std::size_t Layout::firstRowToShow(std::size_t row) const noexcept {
    if (row < firstRow_)
        return row;
    if (rowsFitting_ > 0 && row >= firstRow_ + rowsFitting_)
        return std::min(maxFirstRow_, row + 1 - rowsFitting_);
    return firstRow_;
}

} // namespace adi::ui::session_view
