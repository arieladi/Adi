// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Session View's layout, free of drawing (TM-SV-05): where every part of the agreed sheet stands
// (ADR-0269 d1, collab/window/design/proposals/session-1) and what a point in the view is.
//
// The window paints from it and hit-tests through it; the headless suite checks it against the
// sheet's own numbers. Every measure is in the view's logical pixels at 100 % zoom (the window's zoom
// scales the whole view, as Live's Zoom preference does); a measure the sheet does not give is Live
// 12's, named below and listed in the session window log for the director.
//
// THE PARTS, top to bottom, as the sheet draws them:
// - the strip over the tracks: Launch quantization and the Follow Actions switch at the left, the
//   two-button switch between the Session and the Arrangement at the right (ADR-0269 d2);
// - the bars that hold a group's tracks together, over their titles;
// - the titles, then the slots: tracks as columns from the left, scrolled sideways; the returns
//   (no slots) and the Main column with the scenes pinned at the right; "Drop Files and Devices
//   Here" between the last track and the returns;
// - the scene rows, scrolled up and down; the Track Status row under them, where the slot area ends;
// - the mixer part (In/Out, Sends, Mixer) below, the existing mixer strips under the same columns.
#pragma once

#include "adi/ui/session_view_commands.hpp" // MainView
#include "adi/ui/session_view_model.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace adi::ui::session_view {

/// A rectangle in the view's logical pixels.
struct Box {
    int x = 0, y = 0, w = 0, h = 0;
    [[nodiscard]] bool contains(int px, int py) const noexcept { return px >= x && py >= y && px < x + w && py < y + h; }
    [[nodiscard]] bool empty() const noexcept { return w <= 0 || h <= 0; }
    [[nodiscard]] int right() const noexcept { return x + w; }
    [[nodiscard]] int bottom() const noexcept { return y + h; }
    bool operator==(const Box&) const = default;
};

/// The sheet's measures (session-1.html, at 1920 by 1080, 100 %).
struct Measures {
    int margin = 6;          // the view's inner edge to the first column and from Main to the right
    int stripTop = 5, stripHeight = 20;
    int titleTop = 40, titleHeight = 24;
    int columnPitch = 104;   // a column drawn 102 wide, 2 between
    int columnGap = 2;
    int slotPitch = 22;      // a slot drawn 20 high, 2 between
    int slotGap = 2;
    int titleToSlots = 2;    // from the titles' foot to the first slot
    int mainWidth = 158;     // the Main column with the scenes
    int launchBlock = 19;    // the dark block at a slot's left with the launch triangle
    int mixerGap = 8;        // from the Track Status row's foot to the mixer part
    // The strip's controls, from the view's left and right edges.
    int launchChooserX = 56, launchChooserWidth = 64, launchChooserHeight = 16;
    int followSwitchX = 216, followSwitchWidth = 26, followSwitchHeight = 12;
    int switchWidth = 58, switchHeight = 20, switchHalf = 27;
    // A group's bar over its titles: the outermost 7 px above the titles, 3 high; one level in
    // 3 px above, 2 high (the sheet's two levels; deeper ones are Live's: each 4 px nearer).
    int groupBarTop = 7, groupBarHeight = 3, groupBarStep = 4, innerGroupBarHeight = 2;
    // The empty slot's Stop square and the armed slot's record circle.
    int slotStopSize = 7, slotStopX = 6;
    // The Track Status row's Stop button, from the column's right; Main's Stop All from its left.
    int statusStopSize = 8, statusStopFromRight = 17, statusStopTop = 6, stopAllX = 8;
    int backToArrangementFromRight = 26, backToArrangementSize = 20;
};

/// The sheet's default measures.
[[nodiscard]] const Measures& sheetMeasures() noexcept;

/// What a point of the view is.
enum class Part : std::uint8_t {
    None,
    LaunchQuantization, // the strip's Launch chooser (transport.setLaunchQuantization)
    FollowActions,      // the strip's Follow Actions switch (session.setFollowActionsEnabled)
    SwitchSession,      // the left half of the switch: the Session View
    SwitchArrangement,  // the right half: the Arrangement View
    Title,              // a track's title
    SlotLaunch,         // a slot's launch block (a clip's triangle, an empty slot's Stop or record)
    Slot,               // the rest of a slot
    Status,             // a column's Track Status
    StatusStop,         // its Clip Stop button
    MainTitle,
    SceneLaunch,        // a scene's launch block
    Scene,              // the rest of a scene
    MainStatus,         // Main's Track Status row
    StopAll,            // Stop All Clips
    BackToArrangement,
    DropArea,           // "Drop Files and Devices Here"
    Grid,               // the slot area's ground below the last scene or between columns
};

struct Hit {
    Part part = Part::None;
    std::size_t column = 0, row = 0; // a column for titles, slots and status; a row for slots and scenes
    bool operator==(const Hit&) const = default;
};

/// Where everything stands for one size of the view, one scroll and one model.
class Layout {
  public:
    /// `mixerPart`: the height the mixer part below takes (0 when the mixer is hidden). Columns and
    /// rows come from the model's kinds and counts; the sideways `scroll` and the `first` row shown
    /// are clamped.
    void place(const Model&, int viewWidth, int viewHeight, int mixerPart, int scroll, std::size_t first,
               const Measures& = sheetMeasures());

    [[nodiscard]] const Measures& measures() const noexcept { return m_; }
    [[nodiscard]] int width() const noexcept { return width_; }
    [[nodiscard]] int height() const noexcept { return height_; }
    [[nodiscard]] int scrollX() const noexcept { return scrollX_; }
    [[nodiscard]] std::size_t firstRow() const noexcept { return firstRow_; }
    /// Rows that fit in the slot area, and how many of them hold a scene from `firstRow`.
    [[nodiscard]] std::size_t rowsFitting() const noexcept { return rowsFitting_; }
    [[nodiscard]] std::size_t rowsShown() const noexcept { return rowsShown_; }
    /// The largest sideways scroll and first row the model allows.
    [[nodiscard]] int maxScrollX() const noexcept { return maxScrollX_; }
    [[nodiscard]] std::size_t maxFirstRow() const noexcept { return maxFirstRow_; }

    // The strip over the tracks.
    [[nodiscard]] Box strip() const noexcept;
    [[nodiscard]] Box launchChooser() const noexcept;
    [[nodiscard]] Box followSwitch() const noexcept;
    [[nodiscard]] Box viewSwitch() const noexcept;
    [[nodiscard]] Box switchHalf(MainView) const noexcept;

    /// A column's place, its own width (the drawn one) at its x; returns and Main stay at the right,
    /// tracks scroll beneath the area left of the returns. `visible` is false for a track scrolled
    /// out of that area (its Box is still where it would be).
    [[nodiscard]] Box column(std::size_t c) const noexcept;
    [[nodiscard]] bool columnVisible(std::size_t c) const noexcept;
    /// The area the scrolled tracks are clipped to: from the margin to the first return (or Main).
    [[nodiscard]] Box trackArea() const noexcept;
    [[nodiscard]] Box title(std::size_t c) const noexcept;
    /// A group's bar over the titles of the group and what it holds; `depth` 0 for the outermost.
    struct GroupBar {
        std::size_t column = 0;
        int depth = 0;
        Box box;
    };
    [[nodiscard]] const std::vector<GroupBar>& groupBars() const noexcept { return groupBars_; }
    /// A slot of a clip or group column, by scene row; empty for a row not shown.
    [[nodiscard]] Box slot(std::size_t c, std::size_t row) const noexcept;
    [[nodiscard]] Box launchBlock(std::size_t c, std::size_t row) const noexcept;
    /// The empty slot's Stop square (or the armed slot's record circle's bounds).
    [[nodiscard]] Box slotStop(std::size_t c, std::size_t row) const noexcept;
    /// A return column's body: one ground for the whole slot area, as the sheet draws it.
    [[nodiscard]] Box returnBody(std::size_t c) const noexcept;
    [[nodiscard]] Box status(std::size_t c) const noexcept;
    [[nodiscard]] Box statusStop(std::size_t c) const noexcept;

    [[nodiscard]] Box mainColumn() const noexcept;
    [[nodiscard]] Box mainTitle() const noexcept;
    [[nodiscard]] Box scene(std::size_t row) const noexcept;
    [[nodiscard]] Box sceneLaunch(std::size_t row) const noexcept;
    [[nodiscard]] Box mainStatus() const noexcept;
    [[nodiscard]] Box stopAll() const noexcept;
    [[nodiscard]] Box backToArrangement() const noexcept;

    /// The ground between the last track and the returns: "Drop Files and Devices Here".
    [[nodiscard]] Box dropArea() const noexcept;
    /// The slot area: from the first slot's top to the Track Status row.
    [[nodiscard]] Box slotArea() const noexcept;
    /// Where the mixer part begins, and its height (the existing mixer strips go under the columns).
    [[nodiscard]] int mixerTop() const noexcept { return mixerTop_; }
    [[nodiscard]] int mixerHeight() const noexcept { return mixerHeight_; }

    /// What the point is; the model gives the kinds the hit honours (a return has no slots).
    [[nodiscard]] Hit hit(int x, int y) const noexcept;

    /// The scroll that brings a column and a scene row into view (Live follows the selection).
    [[nodiscard]] int scrollXToShow(std::size_t c) const noexcept;
    [[nodiscard]] std::size_t firstRowToShow(std::size_t row) const noexcept;

  private:
    [[nodiscard]] int rowY(std::size_t row) const noexcept;
    [[nodiscard]] bool rowShown(std::size_t row) const noexcept;

    Measures m_{};
    int width_ = 0, height_ = 0, scrollX_ = 0, maxScrollX_ = 0;
    std::size_t firstRow_ = 0, maxFirstRow_ = 0, rowsFitting_ = 0, rowsShown_ = 0, scenes_ = 0;
    std::vector<ColumnKind> kinds_;
    std::vector<int> columnX_; // per column, before clipping: tracks scrolled, returns pinned
    std::size_t tracks_ = 0;   // clip and group columns, all before the returns
    int tracksRight_ = 0;      // where the scrolled tracks end (the drop area begins)
    int returnsLeft_ = 0, mainLeft_ = 0;
    int slotsTop_ = 0, statusTop_ = 0, mixerTop_ = 0, mixerHeight_ = 0;
    std::vector<GroupBar> groupBars_;
};

} // namespace adi::ui::session_view
