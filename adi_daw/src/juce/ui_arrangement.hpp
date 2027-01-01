// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/auto_fades.hpp"
#include "adi/clip_volume.hpp"
#include "adi/ui/arrangement_geometry.hpp"
#include "adi/ui/automation_mode.hpp"
#include "adi/ui/fade_edits.hpp"
#include "adi/ui/fade_presets.hpp"
#include "adi/ui/locator_edits.hpp"
#include "adi/ui/loop_edits.hpp"
#include "adi/ui/track_edits.hpp"
#include "adi/ui/waveform.hpp"
#include "adi/ui/track_tree.hpp"
#include "ui_controls.hpp"
#include "ui_look.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <vector>
namespace adi::engine { struct AudioRecordingPreview; }
namespace adi::automation { enum class Shape; }

namespace adi::ui {
class AdiRootComponent;
class ArrangementView;
struct LiveMidiTake;
inline constexpr float kPlaybackProblemMarkSize = 9.f;
void paintPlaybackProblemMark(juce::Graphics &, juce::Rectangle<float>);
void addPalette(juce::PopupMenu &, std::int64_t current, std::function<void(int)> pick);
// The Overview (Live 12 manual 6.1, ADR-0129): the whole arrangement in miniature,
// an outline around the part on screen. Drag sideways to scroll, vertically to zoom;
// a double-click zooms out to the whole arrangement.
class ArrangementOverview final : public juce::Component, public juce::SettableTooltipClient {
  public:
    explicit ArrangementOverview(ArrangementView &);
    void paint(juce::Graphics &) override;
    void mouseDown(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    void mouseDoubleClick(const juce::MouseEvent &) override;
    void mouseMagnify(const juce::MouseEvent &, float) override;
    void mouseWheelMove(const juce::MouseEvent &, const juce::MouseWheelDetails &) override;
    // The span the overview draws, in ticks: the arrangement, or what is on screen if longer.
    std::int64_t span() const noexcept;
    // The outline around the visible part, in the overview's pixels.
    juce::Rectangle<float> outline() const noexcept;

  private:
    ArrangementView &view;
    juce::Point<float> last;
    bool pressMoved_ = false; // the press has moved past the shared drag threshold (movedPastSlop)
};
// The title bar's own editor for Rename: Enter commits, Esc cancels, Tab commits
// and moves on to the next track's title (Shift+Tab, the previous), as Live.
class RenameEditor final : public juce::TextEditor {
  public:
    bool keyPressed(const juce::KeyPress &) override;

    std::function<void()> onCommit, onCancel;
    std::function<void(bool forward)> onTab;
};
// The scrub area (Live 12 manual 6.1, p. 161): a click anywhere in it launches
// playback from that point. Holding to loop waits for the transport's loop.
// Clicking a time signature marker selects it. Its menu edits the changes, repairs a fragmentary
// bar and selects or loops to the next signature (manual 6.5).
class ScrubArea final : public juce::Component, public juce::SettableTooltipClient {
  public:
    explicit ScrubArea(ArrangementView &);
    void paint(juce::Graphics &) override;
    void mouseEnter(const juce::MouseEvent &) override;
    void mouseMove(const juce::MouseEvent &) override;
    void mouseExit(const juce::MouseEvent &) override;
    void mouseDown(const juce::MouseEvent &) override;
    // A marker dragged follows the mouse, to the nearest grid line while snapping, never before the
    // first grid line; let go, it moves there, one step (manual 6.5).
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    bool cancelDrag();
    // While a marker is dragged: where it would land; else -1.
    std::int64_t movingTo() const noexcept { return dragged_ >= 0 ? movingTo_ : -1; }
    // Live's loop brace (manual 6.6) along the band's top, over the loop region, dark while the loop
    // is on: a press on it selects it, and the material in the loop with it (Select Loop); dragged by
    // an edge it moves that end, by its bar it moves whole, its length kept, each to the nearest grid
    // line while snapping. Releasing the brace commits its new position in one undo step.
    enum class BracePart { None, Start, End, Bar };
    static constexpr float kBraceHeight = 8.f, kBraceEdge = 5.f;
    BracePart bracePart(juce::Point<float>) const;
    juce::Rectangle<float> braceBox(LoopRange) const;
    // While the brace is dragged: where it would be; else none.
    std::optional<LoopRange> braceMoving() const noexcept {
        return brace_ != BracePart::None ? std::optional<LoopRange>(braceTo_) : std::nullopt;
    }
    // Live's locators (manual 6.4) in the band under the brace, beside the time signature markers: a
    // triangle at each, its name after it. A click selects one and jumps there; a double-click while
    // stopped selects it and plays from it; a drag moves it, to the nearest grid line while snapping,
    // one step when let go. The locator drawn under `x`, by id, or 0.
    std::int64_t locatorAt(float x) const;
    void mouseDoubleClick(const juce::MouseEvent &) override;
    // While a locator is dragged: where it would land; else -1.
    std::int64_t locatorMovingTo() const noexcept { return locatorDragged_ != 0 ? locatorTo_ : -1; }
    // Rename (Ctrl/Cmd+R) or Edit Info Text on a locator: a field over it, holding its name or its
    // info text, selected; Enter commits, one step; Esc cancels.
    bool beginLocatorEdit(std::int64_t id, bool info);
    std::int64_t locatorEditing() const noexcept { return locatorEditing_; }
    // The position of the time signature marker drawn under `x`, or -1.
    std::int64_t markerAt(float x) const;
    // Insert Time Signature Change at `pos` (inserting), or Edit Time Signature on the marker there:
    // a field over the marker, holding the signature in force there, selected; Enter commits, Esc
    // cancels. A value refused keeps the field open, and the Status Bar says why.
    bool beginMeterEdit(std::int64_t pos, bool inserting);
    std::int64_t meterEditing() const noexcept { return editing_; }
    // The scrub area's menu at `at` (a tick): Live's two commands on a fragmentary bar join it there.
    juce::PopupMenu menu(std::int64_t at = -1, bool loopBrace = false);
    RenameEditor editor;

  private:
    juce::Rectangle<float> markerBox(const textproj::Meter &) const;
    juce::Rectangle<float> locatorBox(const Locator &) const;
    void repairFragmentaryBar(std::int64_t at, bool complete);
    void recolourLocator(std::int64_t id, std::int64_t colour);
    void endMeterEdit();
    // The locator being renamed or given info text, and which; the locator pressed, the ticks from
    // it to the press, where a drag would put it, and whether the mouse moved.
    std::int64_t locatorEditing_ = 0;
    bool editingInfo_ = false;
    std::int64_t locatorDragged_ = 0, locatorGrab_ = 0, locatorTo_ = -1;
    bool locatorMoved_ = false;
    void updateDrag(const juce::MouseEvent &, bool scroll);
    float lastDragX_ = 0.f;
    ArrangementView &view;
    std::int64_t editing_ = -1;
    bool inserting_ = false;
    // The marker pressed, the ticks from its start to the press, and where a drag would put it.
    std::int64_t dragged_ = -1, grabbed_ = 0, movingTo_ = -1;
    // The brace's part pressed, the tick pressed, the brace then, and where a drag would put it.
    BracePart brace_ = BracePart::None;
    std::int64_t braceGrab_ = 0;
    LoopRange braceFrom_, braceTo_;
    // The press has moved past the shared drag threshold (movedPastSlop): a locator, the brace or a
    // marker moves only then, and a press that never did is a click, however long it was held.
    bool pressMoved_ = false;
    bool pressMoved(const juce::MouseEvent &e) noexcept { return pressMoved_ = pressMoved_ || movedPastSlop(e); }
};
// The beat-time ruler (Live 12 manual 6.1): bars-beats-sixteenths; drag sideways
// scrolls, vertically zooms; a double-click zooms to the selection, or out to the
// whole arrangement when nothing is selected.
class TimelineRuler final : public juce::Component, public juce::SettableTooltipClient {
  public:
    explicit TimelineRuler(ArrangementView &);
    void paint(juce::Graphics &) override;
    void mouseDown(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    void mouseDoubleClick(const juce::MouseEvent &) override;
    std::function<void(const juce::PopupMenu &)> onTempoMenu;
    RenameEditor tempoEditor;

  private:
    static constexpr int kTempoRowHeight = 12, kTempoLabelWidth = 64;
    void paintTempos(juce::Graphics &) const;
    void beginTempoEdit(std::int64_t);
    std::int64_t tempoPosition(const juce::MouseEvent &) const;
    ArrangementView &view;
    juce::Point<float> last;
    bool pressMoved_ = false; // the press has moved past the shared drag threshold (movedPastSlop)
    std::int64_t tempoEditing_ = 0;
    bool tempoMenuPressed_ = false;
};
// One row per track, on the RIGHT of the clips as in Live's Arrangement View (on the left,
// before the track controls, with the side panels swapped).
class TrackHeaderList final : public juce::Component,
                              public juce::SettableTooltipClient,
                              public juce::DragAndDropTarget,
                              public juce::FileDragAndDropTarget {
  public:
    explicit TrackHeaderList(ArrangementView &);
    void paint(juce::Graphics &) override;
    void resized() override;
    bool focusSelected();
    bool keyStateChanged(bool) override;
    void focusGained(FocusChangeType) override { repaint(); }
    // The focus frame on a track's title or a take lane's header shows only when the keyboard
    // brought the focus there (Esc); a click never draws it (the director, 2 December).
    bool keyboardFocus_ = false;
    // Rename (Ctrl/Cmd+R, the Edit menu): edit this track's name in its title bar.
    bool beginRename(std::int64_t track, bool selectTrack = true);
    std::int64_t renaming() const noexcept { return renaming_; }
    RenameEditor editor;
    void mouseDown(const juce::MouseEvent &) override;
    // A double-click on a track's title brings up the Device View, as Live's.
    void mouseDoubleClick(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    void mouseMove(const juce::MouseEvent &) override;
    bool isInterestedInDragSource(const SourceDetails &) override;
    void itemDragEnter(const SourceDetails &details) override { itemDragMove(details); }
    void itemDragMove(const SourceDetails &) override;
    void itemDragExit(const SourceDetails &) override;
    void itemDropped(const SourceDetails &) override;
    bool isInterestedInFileDrag(const juce::StringArray &) override;
    void fileDragEnter(const juce::StringArray &files, int x, int y) override { fileDragMove(files, x, y); }
    void fileDragMove(const juce::StringArray &, int, int) override;
    void fileDragExit(const juce::StringArray &) override;
    void filesDropped(const juce::StringArray &, int, int) override;

    bool keyPressed(const juce::KeyPress &) override;
    void focusLost(FocusChangeType) override;
    // Main and the Returns at the foot grow upwards. Other rows resize at their bottom edge.
    static constexpr int kSplitLine = 5;
    static constexpr bool onResizeEdge(int y, int height, bool anchored) noexcept {
        return y >= 0 && y < height && (anchored ? y < kSplitLine : y >= height - kSplitLine);
    }
    // Where tracks dragged by their titles would land with the mouse at `y` (Live: "dragging them
    // above or below other tracks", "into or out of the group"): a line at `y`, at the depth they
    // would stand, or the folded or empty group `into`, which they would go to the end of.
    struct Drop {
        TrackDrop to;
        int y = 0;
        std::uint32_t depth = 0;
        std::int64_t into = 0;
    };
    Drop dropAt(int y) const;
    // Where a dragged return would land: among the returns at the foot, before the one under the
    // mouse's upper half or after the one under its lower half; over a group's row or a row it
    // holds, into that group, after its returns (ADR-0247 d2); over the other tracks, before the
    // first; over Main or below, after the last.
    Drop returnDropAt(int y) const;
    // The drop shown while tracks are dragged; empty otherwise.
    std::optional<Drop> drop() const { return moving_ ? std::optional<Drop>(drop_) : std::nullopt; }
    void cancelDrags();

    // Where a row's colour and name begin, past its groups' bands; and its fold switch.
    int nameLeft(std::uint32_t depth) const noexcept;
    juce::Rectangle<float> foldSwitch(std::uint32_t depth, int top) const noexcept;
    // A MIDI track's Rec-Q and Play-Q boxes under its name (MR V.2 §9; N31), in a row tall enough for
    // them; empty where the row is not.
    juce::Rectangle<int> quantizeBox(std::uint32_t depth, int top, int height, bool record) const noexcept;
    // The box's menu: Free (Rec-Q) or Off (Play-Q), then the four grids, the track's ticked.
    juce::PopupMenu quantizeMenu(std::int64_t track, bool record);
    juce::Rectangle<int> automationChooserBox(std::uint32_t depth, int top, int height,
                                              bool device, bool midi = false) const noexcept;
    juce::PopupMenu automationChooserMenu(std::int64_t track, bool device);
    juce::Rectangle<int> automationLaneButtonBox(std::int64_t track, std::uint32_t depth, int top,
                                                 bool add) const noexcept;
    // The take lanes' switch, on the header's second line (the take lanes sheet, ADR-0247 d1), and
    // how far it moves the header's choosers down: nothing on a track without one.
    static constexpr int kTakeSwitchTop = 20, kTakeSwitchHeight = 14;
    juce::Rectangle<int> takeLaneToggleBox(const engine::TrackNode &, std::uint32_t depth, int top) const noexcept;
    int takeSwitchRow(const engine::TrackNode &, std::uint32_t depth) const noexcept;
    juce::Rectangle<int> takeLaneInsertBox(std::uint32_t depth, int top) const noexcept;
#if JUCE_MAC
    static constexpr const char *kInsertTakeLaneKey = "Shift + Option + T";
#else
    static constexpr const char *kInsertTakeLaneKey = "Shift + Alt + T";
#endif
    juce::Rectangle<int> automationLaneRemoveBox(std::uint32_t depth, int top, int height) const noexcept;
    // The bands drawn at most: deeper groups share the last one's place.
    static constexpr std::uint32_t kMaxBands = 16;

  private:
    bool commitRename();
    void endRename();
    ArrangementView &view;
    std::int64_t resizeId = 0, renaming_ = 0;
    int initialHeight = 0;
    int resizeDelta_ = 0;
    bool resizeFromTop_ = false;
    bool resizeLane_ = false;
    std::optional<std::pair<std::int64_t, AutomationTarget>> ordinaryLane_;
    // The track whose title was pressed, to move once the mouse has gone far enough; whether it
    // is moving; whether the press, on one of several selected tracks, selects it alone on release
    // without a drag (Live keeps the selection for the drag).
    std::int64_t moveId_ = 0;
    bool moving_ = false, movingReturn_ = false;
    bool pressMoved_ = false; // the press has moved past the shared drag threshold (movedPastSlop)
    std::int64_t selectOnUp_ = 0;
    // Whether the press was on a fold switch, which does all it does on the press: its release keeps
    // what the Status Bar says.
    bool foldPressed_ = false;
    bool laneButtonPressed_ = false;
    // The automation choosers' Show Automated Parameters Only: they list only what has automation.
    bool showAutomatedOnly_ = false;
    struct ResizeRestore {
        int height = 0;
        std::map<std::int64_t, int> heights;
        std::set<std::int64_t> foldedTracks;
        int zoomHeight = 0;
        int zoomedLaneExtra = 0;
    };
    std::optional<ResizeRestore> resizeBefore_;
    Drop drop_;
    int dropY_ = 0;
};
// What a screen reader finds for one clip on screen (UI-ARCHITECTURE §6). The
// canvas paints every clip itself; JUCE gathers accessibility children only from
// child components, so each visible clip gets one of these: it paints nothing, the
// mouse passes through it, and it is recycled as the view scrolls (§10).
class ClipAccessible final : public juce::Component {
  public:
    explicit ClipAccessible(ArrangementView &);
    void bind(std::int64_t track, std::int64_t clip);
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;
    std::int64_t track = 0, clip = 0;

  private:
    ArrangementView &view;
};
// ONE component paints every clip and hit-tests them itself (ADR-0044).
class ArrangementCanvas final : public juce::Component,
                                public juce::FileDragAndDropTarget,
                                public juce::DragAndDropTarget,
                                public juce::SettableTooltipClient {
  public:
    explicit ArrangementCanvas(ArrangementView &);
    // The engine projection supplies sorted, unique clip IDs.
    void setPlaybackProblemIds(std::vector<std::int64_t> ids);
    [[nodiscard]] bool hasPlaybackProblem(std::int64_t id) const noexcept;
    bool hasInfoAt(juce::Point<int>) const;
    juce::String getTooltip() override;
    void paint(juce::Graphics &) override;
    // The Arrangement uses its timeline. The Status Bar fits the whole clip into the selector.
    void paintWaveform(juce::Graphics &, const engine::ClipNode &, bool muted, std::int64_t pos, float left, float right, float top,
                       float bottom, std::optional<juce::Colour> selectorInk = {}) const;
    void mouseDown(const juce::MouseEvent &) override;
    void mouseDoubleClick(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    bool keyPressed(const juce::KeyPress &) override;
    bool editMaterialSelection(bool deactivate);
    bool deleteSelectedHandle();
    // Automation Mode (AU-01): each track's lane body, where its envelope is drawn and edited; the
    // breakpoint under a point, if any; the one chosen for Delete.
    struct LaneBody {
        const engine::TrackNode *track = nullptr;
        float top = 0, bottom = 0; // the part drawn, cut at the foot
        float scaleBottom = 0;     // the lane's own foot, which the values scale to
        AutomationTarget target;
    };
    std::vector<LaneBody> laneBodies() const;
    bool hasAutomationSelection() const;
    bool automationShortcut(const juce::KeyPress &);
    void clearAutomationSelection(bool keepChosenPoint = false);
    std::optional<std::vector<automation::LaneSpec>> automationRangeLanes() const;
    std::optional<AutomationTarget> automationCommandTarget() const;
    void selectAutomationSpan(std::int64_t begin, std::int64_t end);
    struct AutomationPick {
        std::int64_t track = 0;
        std::uint64_t point = 0;
        AutomationTarget target;
        std::int64_t lane = 0, data = 0;
    };
    std::optional<AutomationPick> automationPointAt(juce::Point<float>) const;
    // The lane whose envelope line, as drawn, passes within a few pixels of a point (A14).
    std::optional<LaneBody> automationLineAt(juce::Point<float>) const;
    const std::optional<AutomationPick> &chosenAutomationPoint() const noexcept { return chosenPoint_; }
    const std::optional<AutomationPick> &hoveredAutomationPoint() const noexcept { return hoveredPoint_; }
    bool isInterestedInFileDrag(const juce::StringArray &) override;
    void fileDragEnter(const juce::StringArray &, int, int) override;
    void fileDragMove(const juce::StringArray &, int, int) override;
    void fileDragExit(const juce::StringArray &) override;
    // A sample dragged from the browser (D1) lands as a file dropped from the desktop does.
    bool isInterestedInDragSource(const SourceDetails &) override;
    void itemDragEnter(const SourceDetails &) override;
    void itemDragMove(const SourceDetails &) override;
    void itemDragExit(const SourceDetails &) override;
    void itemDropped(const SourceDetails &) override;
    void filesDropped(const juce::StringArray &, int, int) override;
    // The names drop goes to the same lane, at the insert marker for a sample.
    void previewSampleDrop(int y, std::int64_t tick, int files, bool existingTrackOnly, int midiFiles = 0);
    void previewDeviceDrop(int y, bool existingTrackOnly);
    void clearDropPreview();
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;
    // One accessible child per clip on screen; on a model or view change only.
    void realiseAccessible();
    // What the reader says for a clip: its track, where it starts, how long it is.
    juce::String describe(std::int64_t track, std::int64_t clip) const;
    const std::vector<std::unique_ptr<ClipAccessible>> &accessible() const noexcept {
        return accessible_;
    }
    juce::String lastAnnouncement;
    // The clip being moved by its bar (§6.7), and where it would land; 0 when none is.
    std::int64_t movingClip() const noexcept { return moving_; }
    // The track a clip being dragged would land on: its own until the mouse is over another lane
    // that can take it.
    std::int64_t movingTrack() const noexcept { return movingTrack_; }
    std::int64_t movingTo() const noexcept { return movingTo_; }
    // The clip whose right edge is being dragged (§6.7), and its length so far; 0 when none.
    std::int64_t resizingClip() const noexcept { return resizing_; }
    std::int64_t resizedLength() const noexcept;
    // A clip's bar, Live's clip title strip: where a drag moves the clip (§6.7), and the
    // width of its right edge, where a drag changes its length.
    static constexpr int kClipBarHeight = 11, kClipEdge = 4;
    // The top of a clip that picks it as a clip and drags it, from the top of its lane: its bar, or
    // about the top 18% of the clip as drawn when that is more (the director, 4 December: "15-20% of
    // the top"), always leaving at least kClipTimeBody pixels below for a time selection. In
    // Automation Mode the body is the envelope's, and on a clip showing its volume curve the
    // curve's, so there only the bar is.
    static constexpr int kClipGrabPercent = 18, kClipTimeBody = 12;
    static constexpr int clipGrabHeight(int laneHeight) noexcept {
        const int drawn = laneHeight - 4;
        const int share = (drawn * kClipGrabPercent + 50) / 100;
        return share > kClipBarHeight ? std::max(kClipBarHeight, std::min(share, drawn - kClipTimeBody)) : kClipBarHeight;
    }
    int clipGrabHeightFor(int laneHeight) const noexcept;
    // The width of the outline round a clip selected as a clip (the fades sheet's 1.4).
    static constexpr float kPickedOutline = 1.4f;
    bool canToggleSelectedClipVolumeCurve() const;
    bool toggleSelectedClipVolumeCurve();
    bool clipVolumeCurveVisible(std::int64_t clip) const { return visibleClipVolumeCurves_.contains(clip); }
    // The clip's volume curve set on the clip (sheet fades-3, 1; ADR-0273 d9), where its line is shown:
    // a click on the line adds a point and a drag moves it, a drag on a point moves it, a double-click on
    // a point removes it, Alt and a drag on a stretch between two points bends it, Ctrl (Cmd on the Mac)
    // and a drag draws freehand. Each gesture is one `clip.setVolumeEnvelope`, one step of Undo; Escape
    // cancels the one in hand. The points as a gesture leaves them, where each is drawn.
    std::optional<std::int64_t> volumeCurveGestureClip() const noexcept {
        return curveDrag_ ? std::optional{curveDrag_->clip} : std::nullopt;
    }
    std::vector<juce::Point<float>> volumeCurvePointsOnScreen(std::int64_t clip) const;
    // Several clips selected (sheet fades-3, 3): a drag on the line of one of them, not on a point, moves the
    // line of every selected audio clip by the same number of dB (clip_volume::moveLevel); with Shift, graded
    // across them in time as a Graded fade is (ADR-0276 d2, ADR-0273 d2), the clip held nearest the full move.
    // A click with no drag still adds a point to the one clip. One batch, one step of Undo; Escape cancels.
    // The clips a line move in hand changes; none when no line move is in hand.
    std::vector<std::int64_t> volumeCurveLineMoveClips() const;
    std::optional<float> volumeCurveLineY(std::int64_t clip, float x) const;
    // Shaping part of the curve (sheet fades-3, 2; Cubase's gestures, as the Arrangement's automation transform):
    // a drag box over points picks them, or a time selection across one clip is a stretch of time; handles
    // appear around them. Shift held while selecting time snaps it from one detected hit to the next
    // (ADR-0273 d9). Each handle drag is one `clip.setVolumeEnvelope`, one step of Undo; Escape cancels it.
    enum class VolumeCurveHandle : std::uint8_t {
        TiltLeft,    // Alt: squeeze or spread the left side only
        MoveAll,
        Scale,       // around the quietest point picked: more or less contrast
        TiltRight,   // Alt: squeeze or spread the right side only
        ScaleMiddle, // towards or away from the average level
        StretchTime,
        RangeLevel   // the one handle of a stretch of time
    };
    std::size_t volumeCurvePickCount() const noexcept { return curvePick_ ? curvePick_->frames.size() : 0; }
    std::optional<juce::Rectangle<float>> volumeCurveShapingBox() const;
    std::optional<juce::Point<float>> volumeCurveHandlePoint(VolumeCurveHandle) const;
    bool volumeCurveShaping() const noexcept { return curveShapeDrag_.has_value(); }
    void mouseMove(const juce::MouseEvent &) override;
    // Whether the clip's length is being changed from the keyboard: Enter with the insert
    // marker at its end, the arrows, then Enter to keep it or Esc to cancel (§41.4.1.3).
    bool keyResizing() const noexcept { return resizing_ != 0 && keyResize_; }
    // Live's fade handles on audio clips (Live 12 manual 6.8; E4): a square at each fade's peak sets
    // its length, a lower square its start, and a diamond its curve. They show over the clip under the mouse, on the
    // selected clips, and on every audio clip while F is held. A drag is one `clip.setFades` batch
    // for the dragged clip and every other selected audio clip.
    struct FadeHandle {
        std::int64_t clip = 0, track = 0;
        bool in = true, curve = false, start = false;
        friend bool operator==(const FadeHandle &, const FadeHandle &) = default;
    };
    std::optional<FadeHandle> fadeHandleAt(int x, int y) const;
    // Which fade of an audio clip's a point is on: within a few pixels of its drawn line or of one of
    // its handles. A double-click there opens the fade editor; elsewhere on the clip, the Clip View.
    static constexpr float kFadeLineHitPixels = 4.f;
    std::optional<bool> fadeLineAt(juce::Point<float>) const; // true: the fade in; false: the fade out
    // Where a handle is drawn, for its clip; nothing when the handle is not shown.
    std::optional<juce::Point<float>> fadeHandlePoint(const FadeHandle &) const;
    // The handle being dragged, and the fade it would set; none when no handle is.
    std::optional<FadeHandle> fadeDragging() const noexcept { return fadeDragCancelled_ ? std::nullopt : fadeDrag_; }
    void setShiftFadeRelation(clip_edit::FadeRelation relation) noexcept { shiftFadeRelation_ = relation; }
    // How a fade drag is shared across the selection (sheet fades-1, 2): beside the pointer while a fade is
    // dragged, a tag says the fade and counts the clips that will change, and with several audio clips
    // selected a chooser under it offers the five relations of Set Fades, in the fade editor's order and
    // names. The button is held, so a relation is picked with its number key (1 to 5); a pick holds for the
    // rest of the drag, over Shift. Unpicked, a plain drag is the same fade on every clip and Shift is the
    // setting's relation (ADR-0276 d2), shown in the chooser as the one in use.
    struct FadeDragChooser {
        juce::Rectangle<float> tag, list; // the list is empty when no relation is offered
        juce::String text;
        std::size_t count = 0;
        clip_edit::FadeRelation relation = clip_edit::FadeRelation::SameLength;
        bool picked = false;
    };
    std::optional<FadeDragChooser> fadeDragChooser() const;
    // The handle last clicked: Delete deletes its fade (manual 6.8).
    std::optional<FadeHandle> selectedFade() const noexcept { return selectedFade_; }
    // F held: every audio clip's handles show (manual 6.8, §42.25's momentary keys).
    bool showFades = false;
    int showFadesKey_ = 'f';
    bool keyStateChanged(bool isKeyDown) override;
    void focusLost(FocusChangeType) override;
    void mouseExit(const juce::MouseEvent &) override;
    // Rename on a selected clip (Ctrl/Cmd+R, the clip's menu; Live 12 manual 6.9, walk-B B14): a field
    // over its title bar holding its name; Enter (or Tab, or leaving it) commits one "Change Value"
    // step, Esc cancels. An empty name is a clip with no name, which shows its track's.
    bool beginClipRename(std::int64_t clip);
    std::int64_t renamingClip() const noexcept { return renamingClip_; }
    RenameEditor clipEditor;
    RenameEditor &automationValueEditor() noexcept { return automationValueEditor_; }
    const juce::String &automationValueReadout() const noexcept { return automationValueReadout_; }
    void resetAutomationValueInput();
    void pulseAutomationUndo(const engine::Snapshot &before);
    void stepAutomationPulse() noexcept;
    void cancelAutomationAddDrag();
    void cancelDrags();
    bool dropPreviewShown() const noexcept { return !dropPreview_.bounds.isEmpty(); }
    juce::String dropStatusText() const;
    bool multiFilePreview() const noexcept { return dropPreviewShown() && dropPreview_.files > 1; }

  private:
    friend class TimelineRuler;
    void paintAutomationRulerTicks(juce::Graphics &, int width, int height) const;
    void clearReleasedFadeHandles();
    struct DropPreview {
        juce::Rectangle<int> bounds;
        bool device = false;
        int files = 0;
        std::int64_t tick = 0;
        friend bool operator==(const DropPreview &, const DropPreview &) = default;
    };
    void setDropPreview(DropPreview);
    std::pair<const engine::TrackNode *, juce::Rectangle<int>> dropLane(int y) const;
    std::int64_t audioDropTick(int x) const;
    DropPreview dropPreview_;
    std::vector<std::int64_t> playbackProblemIds_;
    bool commitClipRename();
    void endClipRename();
    std::int64_t renamingClip_ = 0;
    const engine::ClipNode *selectedAudioClipForVolumeCurve() const;
    const engine::ClipNode *clipVolumeCurveButtonAt(juce::Point<int>) const;
    void toggleClipVolumeCurve(std::int64_t clip);
    void paintClipVolumeCurve(juce::Graphics &, const engine::ClipNode &, float left, float right,
                              float top, float bottom) const;
    std::set<std::int64_t> visibleClipVolumeCurves_;
    bool clipVolumeCurveButtonPressed_ = false;
    struct CurveDrag {
        enum class Kind { Point, Bend, Draw, Line };
        std::int64_t clip = 0;
        Kind kind = Kind::Point;
        clip_volume::Envelope before, points;
        std::size_t index = 0; // the point moved, or the first point of the stretch bent
        double tensionFrom = 0, bendSign = 1;
        float fromY = 0, drawnX = 0;
        bool added = false, changed = false, cancelled = false;
        bool drawing = false; // a freehand stroke begun: the pointer has moved past the drag threshold
        juce::ModifierKeys pressMods; // the press's keys and button, for a Ctrl/Cmd+click let go unmoved
        std::vector<std::pair<double, double>> drawn; // frame and dB, freehand
        // A line move across the selection: each selected audio clip's line, the level under the press,
        // and the selection's place in time for the Shift grading.
        struct LineMate {
            std::int64_t clip = 0, startsAt = 0;
            clip_volume::Envelope before, points;
            double initialFrame = 0;
        };
        std::vector<LineMate> lineMates;
        double lineFromDb = 0;
        std::int64_t lineFirstStart = 0, lineLastStart = 0;
        std::size_t lineDistinctStarts = 0;
        bool lineGradeReversed = false;
    };
    std::optional<CurveDrag> curveDrag_;
    bool curvePress_ = false;
    bool skipCurvePress_ = false; // a Ctrl/Cmd+click replayed as a click on the clip
    bool clipMoveStarted_ = false; // a clip press has moved past the drag threshold: the clips follow
    // The press has moved past the shared drag threshold (movedPastSlop) at some point: from then on it is
    // a drag, and a press that never did is a click, however long it was held.
    bool pressMoved_ = false;
    bool pressMoved(const juce::MouseEvent &e) noexcept { return pressMoved_ = pressMoved_ || movedPastSlop(e); }
    // The point the last click on the line added, while nothing has been committed since: the second
    // click of a double-click there takes it back instead of deleting it as a second step.
    struct CurveAdd {
        std::int64_t clip = 0;
        double sourceFrame = 0;
        std::int64_t txn = 0; // the step that added it, while it is the one Undo would take back
    };
    std::optional<CurveAdd> lastCurveAdd_;
    std::int64_t undoHeadTxn() const;
    // The curve's frames under the clip's columns and its mapping of level to height, as painted.
    struct CurveView {
        float left = 0, right = 0, top = 0, bottom = 0, unity = 0;
        int from = 0;
        std::vector<std::optional<double>> frames; // one per column from `from`
        std::vector<bool> wraps;                   // a column that starts a new pass of a loop
        float y(double level) const;
        double db(float y) const;
        std::optional<double> frameAt(float x) const;
        std::vector<float> xsOf(double frame) const;
        // Which pass of a loop the column under x plays: 0 for a clip that does not loop.
        int passAt(float x) const;
        // Where each of these frames (sorted) is drawn, in every pass, sorted.
        std::vector<float> xsOfSorted(std::span<const std::uint64_t> sortedFrames) const;
    };
    std::optional<CurveView> curveView(const engine::ClipNode &, float left, float right, float top, float bottom) const;
    std::span<const clip_volume::Point> volumeCurveOf(const engine::ClipNode &) const;
    bool beginCurveGesture(const juce::MouseEvent &);
    void dragCurve(const juce::MouseEvent &);
    void endCurveGesture();
    // Shaping part of the curve (sheet fades-3, 2): the points picked by a drag box, by their frames, in the
    // pass of a loop where the box began; the box being drawn; the frame the handles stand on; a drag in hand.
    struct CurvePick {
        std::int64_t clip = 0, passTick = 0;
        std::vector<double> frames; // sorted
    };
    std::optional<CurvePick> curvePick_;
    struct CurveBoxDrag {
        std::int64_t clip = 0;
        juce::Point<float> from, to;
        bool extending = false; // Shift at the press: the time selection is extended, no box is made
        bool strayedOffClip = false; // the pointer left the clip's body: the drag is the ordinary time selection
    };
    std::optional<CurveBoxDrag> curveBoxDrag_;
    struct CurveShapeFrame {
        std::int64_t clip = 0;
        bool range = false;               // a stretch of time, not points
        juce::Rectangle<float> box;       // on screen, the handles on its edges
        float spanLeft = 0, spanRight = 0; // where the first and last picked points, or the stretch's ends, are drawn
        double frameLeft = 0, frameRight = 0;
        std::vector<std::size_t> picked; // indexes into the curve's points
    };
    std::optional<CurveShapeFrame> curveShapeFrame() const;
    std::optional<juce::Point<float>> curveShapeHandlePoint(const CurveShapeFrame &, VolumeCurveHandle) const;
    std::optional<VolumeCurveHandle> curveShapeHandleAt(const CurveShapeFrame &, juce::Point<float>) const;
    struct CurveShapeDrag {
        CurveShapeFrame frame;
        VolumeCurveHandle handle = VolumeCurveHandle::MoveAll;
        CurveView shown;
        clip_volume::Envelope before, points;
        std::vector<double> pickedAfter;
        juce::Point<float> lastPosition, distance;
        double sampleRate = 0;
        std::uint64_t generation = 0;
        bool sideOnly = false, cancelled = false;
        bool pastSlop = false; // moved the shared drag threshold from the press: a slip is still a click
    };
    std::optional<CurveShapeDrag> curveShapeDrag_;
    std::optional<VolumeCurveHandle> curveShapeHover_;
    bool curveShapePress_ = false;
    clip_volume::Envelope shapedVolumeCurve(const CurveShapeDrag &, std::vector<double> &pickedAfter) const;
    bool beginCurveShaping(const juce::MouseEvent &);
    void dragCurveShaping(const juce::MouseEvent &);
    void endCurveShaping();
    void beginCurveBox(const juce::MouseEvent &);
    void finishCurveBox(const juce::MouseEvent &);
    void snapSelectionToHits(const juce::MouseEvent &);
    void paintCurveShaping(juce::Graphics &, const engine::ClipNode &, float left, float right, float top,
                           float bottom) const;
    // A clip's body on screen (under its title strip), and the clip and track: every clip drawn.
    struct ClipBody {
        const engine::TrackNode *track = nullptr;
        const engine::ClipNode *clip = nullptr;
        float left = 0, right = 0, top = 0, bottom = 0;
    };
    std::vector<ClipBody> clipBodies() const;
    std::optional<juce::Point<float>> fadeHandlePoint(const FadeHandle &, const ClipBody &) const;
    bool fadeHandlesShown(const engine::ClipNode &) const;
    // A clip's fades as drawn: what the snapshot holds, or what a drag would set.
    void fadesOf(const engine::ClipNode &, engine::ClipFadeHandles &in, engine::ClipFadeHandles &out, std::optional<double> &inTension,
                 std::optional<double> &outTension) const;
    std::span<const engine::FadeShapePoint> fadeShapeOf(const engine::ClipNode &, bool in) const;
    void paintFades(juce::Graphics &, const engine::ClipNode &, float left, float right, float top,
                    float bottom) const;
    std::optional<FadeHandle> fadeDrag_, selectedFade_;
    std::vector<FadeDragTarget> fadeDragTargets_;
    clip_edit::CrossfadePlan fadeJoin_;
    clip_edit::FadeChange fadeDragRecipe_;
    clip_edit::FadeRelation shiftFadeRelation_ = clip_edit::FadeRelation::Graded;
    bool fadeDragCancelled_ = false;
    bool fadeBendFromAlt_ = false;
    int fadeFromX_ = 0;
    std::string fadeDragStatus_;
    void showFadeDragCount();
    void clearFadeDragCount();
    // Once the pointer passes the drag threshold, plan at its last position when it moves or a relation is picked.
    void updateFadeDrag(const juce::MouseEvent &);
    void planHeldFadeDrag();
    clip_edit::FadeRelation heldFadeRelation() const noexcept;
    void paintFadeDragChooser(juce::Graphics &) const;
    std::optional<clip_edit::FadeRelation> fadeDragPicked_;
    juce::Point<float> fadeDragPointer_;
    std::int64_t fadeDragAtTick_ = 0;
    std::size_t fadeDragAudioClips_ = 0;
    bool fadeDragShift_ = false, fadeDragMoved_ = false;
    // Automation Mode: the breakpoint being dragged, where it is shown now, and the chosen one.
    void paintAutomation(juce::Graphics &) const;
    bool automationDown(const juce::MouseEvent &);
    bool beginAutomationStroke(const juce::MouseEvent &);
    void updateAutomationStroke(const juce::MouseEvent &);
    struct AutomationStroke {
        AutomationTarget target;
        std::int64_t track = 0, lastTick = 0, end = 0;
        std::uint64_t generation = 0;
        std::map<std::int64_t, double> values;
        float top = 0, bottom = 0, lastY = 0, valueY = 0;
        double lastValue = 0;
        std::set<std::int64_t> held;
        bool cancelled = false;
    };
    std::optional<AutomationStroke> automationStroke_;
    using AutomationLaneKey = std::pair<std::int64_t, AutomationTarget>;
    std::vector<AutomationLaneKey> allAutomationLanes() const;
    bool automationSelectionDown(const juce::MouseEvent &);
    void rememberAutomationSelection(const AutomationLaneKey &destination, bool restart);
    bool automationLaneSelected(const LaneBody &) const;
    bool automationPickIsCurrent(const AutomationPick &) const;
    std::optional<Selection> automationSelection_;
    std::optional<AutomationLaneKey> automationSelectionAnchor_;
    std::vector<AutomationLaneKey> automationSelectionTargets_;
    enum class AutomationTransformHandle : std::uint8_t {
        TopLeft, Top, TopRight, Right, BottomRight, Bottom, BottomLeft, Left
    };
    struct AutomationTransformBounds {
        AutomationLaneKey target;
        std::int64_t laneId, dataId, begin, end;
        float top, bottom, visibleBottom;
    };
    struct AutomationTransformDrag {
        AutomationTransformBounds bounds;
        AutomationTransformHandle handle;
        juce::Point<float> lastPosition;
        juce::Point<float> distance;
        std::int64_t begin, end;
        std::array<double, 4> values{0.0, 1.0, 0.0, 1.0};
        std::uint64_t generation = 0;
        bool cancelled = false;
    };
    std::optional<AutomationTransformBounds> automationTransformBounds() const;
    juce::Rectangle<float> automationTransformBox(const AutomationTransformBounds &) const;
    std::array<juce::Point<float>, 8> automationTransformHandles(const AutomationTransformBounds &) const;
    std::optional<AutomationTransformHandle> automationTransformHandleAt(const AutomationTransformBounds &,
                                                                         juce::Point<float>) const;
    bool beginAutomationTransform(const juce::MouseEvent &);
    void updateAutomationTransform(const juce::MouseEvent &);
    void finishAutomationTransform(const juce::MouseEvent &);
    void paintAutomationTransform(juce::Graphics &) const;
    std::optional<juce::Point<float>> automationTransformHover_;
    std::optional<AutomationTransformDrag> automationTransformDrag_;
    struct AutomationValueAddress {
        AutomationTarget target;
        std::int64_t track=0,lane=0,data=0,tick=0;
        std::optional<std::uint64_t> point;
        double value=0;
        juce::Point<int> anchor;
    };
    std::optional<AutomationValueAddress> automationValueAt(juce::Point<float>,bool snapToGrid,
                                                           bool allowAdd) const;
    void automationContextMenu(const juce::MouseEvent &);
    struct TakeGesture {
        std::int64_t track, lane, anchor;
        std::uint64_t generation;
        std::optional<std::int64_t> wholeAudioClip;
        bool swipe = false;
        bool dragged = false;
    };
    std::optional<TakeGesture> takeGesture_;
    void updateLaneDrag(const juce::MouseEvent &, bool scroll);
    bool lanePress_ = false;
    bool draggingTimeRange_ = false;
    void simplifyAutomationEnvelope(const AutomationValueAddress &, std::int64_t begin,
                                    std::int64_t end, std::uint64_t generation);
    void insertAutomationShape(const AutomationValueAddress &, automation::Shape, std::int64_t begin,
                               std::int64_t end, std::uint64_t generation);
    void beginAutomationValueEdit(const AutomationValueAddress &);
    void commitAutomationValue();
    void endAutomationValueEdit(bool refocus=true);
    bool resolveAutomationValue(const AutomationValueAddress &,const TrackEnvelope &) const;
    void showAutomationValue(const AutomationTarget &, double, juce::Point<float>, bool dragging = false);
    void clearAutomationValueReadout();
    void paintAutomationValueReadout(juce::Graphics &) const;
    RenameEditor automationValueEditor_;
    std::optional<AutomationValueAddress> automationValueAddress_;
    struct KeyboardAutomationDraft {
        AutomationValueAddress address;
        std::int64_t tick;
        double value;
    };
    std::optional<AutomationLaneKey> keyboardAutomationLane_;
    std::optional<AutomationPick> keyboardAutomationFocus_;
    std::optional<KeyboardAutomationDraft> keyboardAutomationDraft_;
    bool keyboardValueEditing_ = false;
    std::optional<AutomationLaneKey> automationEditingLane() const;
    std::optional<AutomationLaneKey> automationKeyboardLane() const;
    void focusAutomationKeyboardLane(const AutomationLaneKey &, std::int64_t tick,
                                     std::optional<AutomationPick> focused = {});
    bool addAutomationKnotAt(std::int64_t track, const AutomationTarget &, std::int64_t tick);
    // The new breakpoint takes keyboard focus.
    void chooseAddedAutomationPoint(std::int64_t track, const AutomationTarget &, std::int64_t tick);
    bool navigateAutomationWithAlt(const juce::KeyPress &, const AutomationLaneKey &);
    bool automationKeyPressed(const juce::KeyPress &);
    std::set<std::pair<std::int64_t, std::uint64_t>> restoredPoints_;
    double pulseUntil_ = 0.;
    bool draggingAutomationValue_ = false;
    juce::String automationValueReadout_;
    juce::GlyphArrangement automationValueGlyphs_;
    juce::Rectangle<float> automationValueReadoutBounds_;
    struct AutomationSegmentPick {
        AutomationPick left, right;
    };
    std::optional<AutomationSegmentPick> chosenSegment_;
    struct AutomationAddDrag {
        AutomationTarget target;
        std::int64_t track, tick;
        double value;
        std::uint64_t generation;
        bool cancelled = false;
        bool segment = false;
    };
    struct AutomationDragPoint {
        std::uint64_t id;
        std::int64_t time;
        double value;
        std::uint8_t curve;
        float tension;
    };
    struct AutomationDragLane {
        std::int64_t track = 0, lane = 0, data = 0;
        AutomationTarget target;
        std::vector<AutomationDragPoint> points;
        std::vector<std::int64_t> pointTimes;
        std::vector<std::uint64_t> overwritten;
    };
    struct AutomationDrag {
        enum class Axis { Undecided, Horizontal, Vertical };
        std::vector<AutomationDragLane> lanes;
        juce::Point<float> origin, lastPointer, pendingShift;
        std::int64_t anchorTick = 0, anchorData = 0, timeDelta = 0;
        double horizontalTravel = 0, valueDelta = 0;
        Axis shiftAxis = Axis::Undecided;
        float height = 1;
        std::uint64_t generation = 0;
        std::optional<AutomationSegmentPick> segment;
        bool movesSelection = false, cancelled = false;
        std::optional<std::pair<std::int64_t, std::int64_t>> spliceBounds;
    };
    bool beginSingleAutomationDrag(const AutomationPick &, const juce::MouseEvent &);
    bool beginSelectedAutomationDrag(const AutomationPick &, const juce::MouseEvent &);
    void updateOverwrittenAutomationPoints(AutomationDrag &, const engine::Snapshot &);
    struct AutomationSegmentHit {
        LaneBody body;
        AutomationPick left, right;
        double leftValue = 0.0, rightValue = 0.0;
        std::uint8_t curve = 0;
        float tension = 0.f, distance = 0.f;
        std::size_t rightIndex = 0;
        bool held = false, diagonal = false;
    };
    std::optional<AutomationSegmentHit> automationSegmentAt(juce::Point<float>, float maxDistance) const;
    struct AutomationCurvePreview {
        std::uint64_t point;
        std::uint8_t curve;
        float tension;
    };
    std::optional<AutomationCurvePreview> automationCurvePreview(const LaneBody &, const TrackEnvelope &) const;
    bool beginAutomationSegmentDrag(const juce::MouseEvent &);
    void updateAutomationDrag(const juce::MouseEvent &);
    bool commitAutomationDrag(const AutomationDrag &);
    std::optional<AutomationDrag> automationDrag_;
    struct AutomationCurveDrag {
        AutomationPick left;
        std::uint64_t right = 0, generation = 0;
        float originY = 0, initialTension = 0, tension = 0, direction = 1;
        bool cancelled = false;
        float tensionAt(float y) const noexcept;
    };
    std::optional<AutomationCurveDrag> automationCurveDrag_;
    void commitAutomationCurve(const AutomationPick &left, std::uint64_t right, std::uint8_t shape, float tension);
    std::optional<AutomationPick> pointDrag_, chosenPoint_;
    // The breakpoint under the pointer, drawn in Live's hover look (a lighter blue dot).
    std::optional<AutomationPick> hoveredPoint_;
    void hoverAutomationPoint(std::optional<AutomationPick>);
    enum class AutomationPointClick { None, Delete, Select };
    AutomationPointClick automationPointClick_ = AutomationPointClick::None;
    bool suppressAutomationDoubleClick_ = false, ignoringAutomationClick_ = false;
    void finishAutomationPointClick(const AutomationPick &);
    std::int64_t pointTick_ = 0;
    bool automationAddDragIsCurrent() const;
    void updateAutomationAddDrag(const juce::MouseEvent &);
    std::optional<AutomationAddDrag> automationAddDrag_;
    double pointValue_ = 0;
    std::int64_t fadeTicks_ = 0, hoverClip_ = 0;
    double fadeTension_ = 0, fadeTensionFrom_ = 0;
    int fadeFromY_ = 0;
    // What a screen reader hears after a key moves the selection.
    void announce(const juce::String &);
    juce::String spokenSelection() const;
    // Live's left and right arrows (online §41.4.1.3): by the grid, or to a clip's edge with
    // Ctrl (Option on the Mac); with Shift they select.
    bool arrow(bool forward, const juce::ModifierKeys &);
    // The nearest clip edge on the selected track after `tick`, or before it; `tick` if none.
    std::int64_t clipEdge(std::int64_t tick, bool forward) const;
    enum class ResizeEdge { None, Left, Right };
    void beginResize(const engine::ClipNode &, std::int64_t track, ResizeEdge, bool stretch = false);
    void resizeAtPointer(const juce::MouseEvent &);
    void resizeTo(std::int64_t tick, std::int64_t minLength);
    std::optional<std::int64_t> commitResize();
    // Shift+click: the selection from its anchor to the point clicked, across tracks too (§6.9).
    void extendTo(int x, int y, bool snapToGrid);
    // Delete or 0 on a time selection, on every selected track, as one undo step.
    bool rangeEdit(bool deactivate);
    bool moveTimeSelection(std::int64_t target, bool linkBrace = false);
    void selectPlacedClips(std::int64_t primary);
    struct RangeDrag {
        Selection from;
        std::int64_t to;
        bool cancelled = false;
    };
    std::optional<RangeDrag> rangeDrag_;
    std::int64_t moving_ = 0, movingFrom_ = 0, movingTo_ = 0, grabTicks_ = 0, movingSource_ = 0, movingTrack_ = 0;
    std::int64_t resizing_ = 0, resizeTrack_ = 0, resizeStart_ = 0, resizeFrom_ = 0, resizeLength_ = 0;
    std::optional<std::int64_t> resizeLimit_;
    std::optional<juce::Point<float>> resizePointer_; // where the last preview was read
    ResizeEdge resizeEdge_ = ResizeEdge::None;
    bool keyResize_ = false, stretching_ = false;
    std::optional<std::pair<std::int64_t, std::int64_t>> clipTimeBounds_;
    // A plain press on the bar of one of several selected clips keeps them for the drag; released
    // without one, it selects that clip alone, from where it was pressed.
    bool selectOnUp_ = false;
    juce::Point<int> pressedAt_;
    // Ctrl/Cmd+press on a picked clip's bar: let go on release only if no drag came of it.
    std::int64_t toggleOnUp_ = 0;
    // The drag holds Ctrl (Option on the Mac): released, it copies the clips instead of moving them.
    bool copying_ = false;
    bool contextMenuPress_ = false;
    bool emptyTrackPress_ = false, emptyTrackClick_ = false;
    bool emptyTrackDoubleClicked_ = false;
    bool inEmptyTrackArea(juce::Point<int>) const;
    bool moveOntoReturn(const engine::TrackNode *target) const;
    void addTrackInEmptyArea(juce::Point<int>);
    bool movingToNewTrack_ = false;
    // The offset the drag gives every selected clip: the dragged clip's, stopped where the earliest
    // of them reaches the arrangement's start.
    std::int64_t movingDelta() const noexcept { return movingTo_ - movingFrom_; }
    // While several selected clips are dragged across tracks, the ones that change track, each
    // with the track it lands on (`clipsAcross`); the track a clip is drawn on while dragging.
    std::vector<std::pair<std::int64_t, std::int64_t>> movingAcross_;
    std::int64_t movingTargetOf(std::int64_t clip) const noexcept;
    // The clip's bar under a point and the edge closest to the pointer, if within reach.
    const engine::ClipNode *barAt(int x, int y, std::int64_t &track, ResizeEdge &edge) const;
    // A group's lane, row `at`: Live's overview of the clips of what it holds.
    void paintGroupLane(juce::Graphics &, std::size_t at, int y, int h, juce::Colour) const;
    // Draw the snapshot's note bars over the body, spreading the keys used by
    // the clip over its height (Live 12 manual 6.1).
    void paintNotes(juce::Graphics &, const engine::ClipNode &, bool muted, std::int64_t pos, std::int64_t clipEnd,
                    float left, float right, float top, float bottom) const;
    void paintLiveMidiTake(juce::Graphics &, const LiveMidiTake &, const engine::TrackNode &,
                           std::size_t trackNumber, int y, int height) const;
    std::vector<std::unique_ptr<ClipAccessible>> accessible_;
    ArrangementView &view;
    juce::Point<float> last;
    bool panning = false;
};
// Bitwig's project view (Master Reference 10, Figure 32; the director, 28 October 2026), drawn as
// the Arrangement sheet's "Show" chooser over the track names: "Show", then the view chosen ("All
// groups", or the group's name, in the accent while a group is chosen, so a view that leaves tracks
// out always says so), and the arrow of its menu.
class ProjectViewButton final : public juce::Button {
  public:
    ProjectViewButton();
    void paintButton(juce::Graphics &, bool over, bool down) override;
    static constexpr const char *kAllGroups = "All groups";
};
// A button of the bar over the track names (the Arrangement sheet; language.png part B): a box of
// its own, with its label or its glyph; or a cell of a group, lit in the accent while on.
class BarButton final : public juce::Button {
  public:
    using Glyph = std::function<void(juce::Graphics &, juce::Rectangle<float>, juce::Colour)>;
    BarButton(const juce::String &name, const juce::String &tooltip, bool cell, Glyph = {});
    void paintButton(juce::Graphics &, bool over, bool down) override;
    const bool cell;

  private:
    Glyph glyph_;
};
// The bar over the track names and their controls, level with the beat ruler (the Arrangement
// sheet, arrangement.png; ADR-0244 d8; DF-W25), left to right: Flip Sides (the track names to the
// window's other side, ADR-0080); Show, the project view; the track row's sections, In/Out, Sends,
// Returns, Mixer and Track Delay, in one group; Live's Optimize Arrangement Height and Width (H, W)
// and Auto-zoom in another, all three about the tracks' size (Auto-zoom moved here from the strip
// down the window's right edge, the director's Mac test of 4 December); Automation Mode; Lock
// Envelopes.
class NamesBar final : public juce::Component {
  public:
    NamesBar();
    void paint(juce::Graphics &) override;
    void resized() override;
    BarButton flip;
    ProjectViewButton show;
    BarButton inOut, sends, returns, mixer, delay;
    BarButton height, width, autoZoom;
    BarButton automation, lock;
    // Show's least width: "Show" and a few letters of the view.
    static constexpr int kShowMin = 80;

  private:
    // The two groups' boxes, drawn behind their cells.
    juce::Rectangle<float> sections_, sizes_;
};
// One pixel wide, above the canvas, transparent to the mouse (ADR-0050 d2): moving
// it repaints two thin strips, never the arrangement.
class ArrangementPlayhead final : public juce::Component {
  public:
    ArrangementPlayhead() { setInterceptsMouseClicks(false, false); }
    void paint(juce::Graphics &g) override { g.fillAll(look::dropTarget); }
};
// Auto Fades (sheet fades-1, 1; ADR-0273 d6), as Cubase's: off by default, a short fade at every clip edge
// applied only while playing and never stored on a clip; for the song, or for one track (which follows the
// song until it has its own). Three switches, each its own field (the director's answer of 1 December): fade
// in at clip starts, fade out at clip ends, crossfade where clips touch; In and Out are the lengths, the law
// is the crossfade's. A track's box can give the track back to the song's setting. Each change is one
// `arranger.setAutoFades`, one step of Undo. Shown in a call-out from a track name's right-click.
class AutoFadesPanel final : public juce::Component {
  public:
    AutoFadesPanel(AdiRootComponent &, std::optional<std::int64_t> scope);
    static constexpr int kWidth = 788, kHeight = 90;
    void paint(juce::Graphics &) override;
    void resized() override;
    // What the store holds for this scope now, into the controls.
    void refresh();
    const AutoFadeSettings &settings() const noexcept { return settings_; }
    std::optional<std::int64_t> track() const noexcept { return track_; }
    // A track's box: whether the track has Auto Fades of its own, or follows the song's.
    bool trackHasOwn() const noexcept { return own_; }
    juce::ToggleButton fadeInSwitch{"Fade in at clip starts"}, fadeOutSwitch{"Fade out at clip ends"},
        crossfadeSwitch{"Crossfade where clips touch"};
    juce::TextEditor in, out;
    juce::ComboBox law;
    juce::TextButton useSong{"Use the song's Auto Fades"}; // a track's box only

  private:
    juce::Component::SafePointer<AdiRootComponent> root_;
    std::optional<std::int64_t> track_;
    AutoFadeSettings settings_;
    bool own_ = false;
    void commit(AutoFadeSettings next);
    void commitLength(juce::TextEditor &, double AutoFadeSettings::*field);
};
// The Curve slider of the fade editor (sheet fades-1, 3): the bend of the whole curve, -100 to +100, drawn
// as the sheet draws it: a dark track, lit in the accent up to a round thumb. Its number is the panel's. The
// shared value control (ADR-0278 d11, d13): Shift drags finer, a value can be typed, Delete, a double-click or
// Ctrl/Cmd+click returns it to 0.
class FadeBendSlider final : public ValueSlider {
  public:
    FadeBendSlider();
    void paint(juce::Graphics &) override;
};
// The fade editor (sheet fades-1, 3; ADR-0273 d3, d7), opened by a double-click on a fade: its curve takes
// as many points as wanted. A click on the line adds one, a drag moves one, a double-click removes one,
// Alt and a drag on a stretch between two points bends it; the shape tiles, the Curve slider and the
// presets change it; Escape puts back a drag in hand. Length, in its unit, and "Shared across clips" (the
// relations of the Arrangement's Set Fades) set the selected clips' lengths. Done writes every selected
// clip with that fade, one batch, one step of Undo; Cancel writes nothing. A fade without points of its
// own starts from the curve it plays. The clip's own sound is drawn behind the curve as it will be heard.
// The Crossfade tab shows the fade out of the earlier of two overlapping selected clips and the fade in
// of the later on one picture, both clips' sound behind them: never longer than the overlap, and never
// made where the clips only touch.
class FadeEditorPanel final : public juce::Component {
  public:
    FadeEditorPanel(AdiRootComponent &, std::vector<std::int64_t> clips, bool in,
                    std::optional<std::int64_t> pointer = std::nullopt);
    static constexpr int kWidth = 1096, kHeight = 464, kTabsTop = 12;
    void paint(juce::Graphics &) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    bool keyPressed(const juce::KeyPress &) override; // Escape puts back the drag in hand
    bool fadeIn() const noexcept { return in_; }
    void setSide(bool in);
    // The Crossfade tab; false, saying why, when no two selected clips on one lane meet.
    bool showCrossfade();
    bool onCrossfade() const noexcept { return crossfade_; }
    // The curve in hand: the side's, or on the Crossfade tab the one last touched.
    const engine::FadeShape &shape() const noexcept;
    void setShape(engine::FadeShape);
    // Where a point of the curve in hand is drawn, and the curve's height at a place along it.
    juce::Point<float> pointOnScreen(const engine::FadeShapePoint &) const;
    float lineY(float x) const;
    juce::Rectangle<float> curveArea() const noexcept { return {16.f, 48.f, 700.f, 330.f}; }
    // Write what changed on either side (its curve, its length), or the crossfade, in one step of Undo;
    // nothing when nothing changed. False when nothing could be written.
    bool done();
    std::size_t clipCount() const noexcept { return clips_.size(); }
    juce::TextButton fadeInTab{"Fade In"}, fadeOutTab{"Fade Out"}, crossfadeTab{"Crossfade"}, cancel{"Cancel"},
        doneButton{"Done"};
    // The six shape tiles (Linear, Equal power, Slow start, Fast start, S-curve, Steep S): a click starts
    // the curve again from one.
    juce::Rectangle<float> tileArea(int index) const;
    static engine::FadeShape preset(int index);
    // Length, typed in its unit (ms or beats), and how it is shared across the selected clips.
    juce::TextEditor lengthBox;
    juce::ComboBox lengthUnit, sharingChooser;
    clip_edit::FadeRelation sharing() const noexcept;
    // The length now, in ticks: the first clip's fade, or on the Crossfade tab the ramp in hand.
    std::int64_t lengthTicks() const;
    FadeBendSlider bendSlider;
    // Presets: a chooser of saved fades (a name typed in it names the next Save), Save, Delete, and the
    // fade new fades start from. Kept in the root's FadePresets, which the application keeps in a file.
    juce::ComboBox presetChooser;
    juce::TextButton savePreset{"Save"}, deletePreset{"Delete"}, makeStart{"Make this the fade new fades start from"};
    FadePreset currentFade() const;
    void applyPreset(const FadePreset &);
    // The Crossfade tab's switches: equal power or equal gain, Link lengths, Mirror, Slide the cut.
    juce::ToggleButton equalPowerSwitch{"Equal power"}, linkSwitch{"Link lengths"}, mirrorSwitch{"Mirror"},
        slideSwitch{"Slide the cut"};
    bool crossfadeAvailable() const noexcept { return !pairs_.empty(); }
    bool crossfadeOnlyTouches() const noexcept { return pairs_.empty() && touching_; }
    const engine::FadeShape &crossfadeShape(bool in) const noexcept { return in ? crossIn_ : crossOut_; }
    struct Ramp {
        std::int64_t begin = 0, end = 0;
    };
    // The first pair's overlap left to crossfade, the fade in's (`in`) or the fade out's ramp in it, and
    // where the two meet.
    Ramp crossfadeWindow() const noexcept;
    Ramp crossfadeRamp(bool in) const noexcept;
    std::int64_t crossfadeCut() const noexcept { return cut_; }
    // A curve of the Crossfade tab: its height at x, and where one of its points is drawn.
    float crossfadeLineY(bool in, float x) const;
    juce::Point<float> crossfadePoint(bool in, const engine::FadeShapePoint &) const;
    // The equal power or the equal gain law as points.
    static engine::FadeShape crossfadeLaw(bool equalPower);
    // The sound drawn behind the curve at x, as it will be heard: the clip's peak there times its fade, 0
    // to 1; none without the clip's peaks. On the Crossfade tab, `later` picks the clip that fades in.
    std::optional<float> soundAt(float x, bool later = true) const;
    std::function<void()> onClose;

  private:
    struct Pair {
        std::int64_t earlier = 0, later = 0;
        Ramp window;
        std::int64_t track = 0;
        std::optional<std::int64_t> lane;
        std::int64_t earlierStart = 0, earlierEnd = 0, laterStart = 0, laterEnd = 0;
        bool opened = false;
    };
    juce::Component::SafePointer<AdiRootComponent> root_;
    std::vector<std::int64_t> clips_;
    std::int64_t pointer_ = 0;
    bool in_ = true, crossfade_ = false;
    engine::FadeShape shape_; // the side shown, as edited
    // The length typed for the side shown, in its unit (beats or ms); 0 until one is.
    double typedLength_ = 0;
    bool lengthTyped_ = false, beats_ = false;
    bool shapeChosen_ = false; // the side shown: its curve acted on
    // Each side as the editor opened on it, and as edited so far (the side shown is in shape_ and the
    // length fields above): both kept while the editor is open, Done writing every side that changed.
    struct SideEdit {
        engine::FadeShape start, shape;
        double typedLength = 0;
        bool lengthTyped = false, beats = false, chosen = false;
        int sharing = 1; // its "Shared across clips" choice, as the chooser's id (1: the same length)
    };
    clip_edit::FadeRelation sharingOf(std::size_t side) const noexcept; // a side's kept sharing choice
    std::array<SideEdit, 2> sideEdits_{};
    bool opened_ = false;
    void keepSide();          // the side shown into sideEdits_
    void restoreSide(bool in); // a side's edits back into the fields of the side shown
    // The text the Length box was last given: leaving the box with it unchanged types nothing.
    juce::String lengthShown_;
    // The Crossfade tab: the pairs that overlap (the first is drawn), whether some only touch, the two
    // curves, their lengths in ticks and the tick where they meet; which curve is in hand.
    std::vector<Pair> pairs_;
    bool touching_ = false, crossTouched_ = false, crossExisted_ = false, outInHand_ = false;
    engine::FadeShape crossIn_, crossOut_;
    std::int64_t inTicks_ = 0, outTicks_ = 0, cut_ = 0;
    // The fade out's ramp centre less the fade in's: 0 for a crossfade made here, else as the clips have it.
    std::int64_t outShift_ = 0;
    // The crossfade as the tab stands, and as the editor read it: a touched crossfade is written only where
    // it differs from what was read (a switch clicked to where it was changes nothing).
    struct CrossfadeState {
        std::int64_t inTicks = 0, outTicks = 0, cut = 0, outShift = 0;
        engine::FadeShape in, out;
        bool equalPower = true;
        bool operator==(const CrossfadeState &) const = default;
    };
    CrossfadeState crossRead_;
    CrossfadeState crossfadeState() const;
    // A drag in hand: a point, or a bend, or the cut slid; what Escape puts back.
    std::optional<std::size_t> dragging_;
    bool bending_ = false, dragCancelled_ = false;
    std::optional<std::int64_t> slidingFrom_;
    float slideX_ = 0;
    engine::FadeShape shapeAtPress_, otherAtPress_;
    engine::FadeShapePoint pointAtPress_{}; // the point in hand as the press left it (added, if the press added it)
    bool touchedAtPress_ = false, chosenAtPress_ = false;
    bool pastSlop_ = false; // the press has moved past the shared drag threshold (latched until the next press)
    double tensionFrom_ = 0, bendSign_ = 1;
    float fromY_ = 0;
    double bend_ = 0; // the Curve slider's value
    // The Curve slider's gesture: the curve in hand, the slider's value and the side's chosen mark when it
    // started. Each move bends that curve afresh; any other change to the curve ends the gesture (syncBend).
    struct BendStart {
        engine::FadeShape shape;
        double value = 0;
        bool chosen = false;
    };
    std::optional<BendStart> bendStart_;
    void markShapeChanged(); // a curve acted on: the side chosen, or the crossfade touched and mirrored
    engine::FadeShape startingShape(bool in) const;
    engine::FadeShape clipShape(const engine::ClipNode *, bool in) const; // the curve a clip's side plays, as points
    engine::FadeShape &held() noexcept;
    bool outHeld() const noexcept { return crossfade_ && outInHand_; }
    double valueFor(bool out, double position) const;
    double positionFor(bool out, float x) const;
    float fractionFor(bool out, double position) const;
    float gainY(double gain) const;
    double valueAt(double position) const { return valueFor(outHeld(), position); }
    double positionAt(float x) const { return positionFor(outHeld(), x); }
    void shapeChanged();
    void syncBend();
    void showTab();
    void findPairs();
    void clampCut();
    // A length in its unit and in ticks, from a tick inward (`forward`) or back from it.
    double unitsOf(std::int64_t ticks, std::int64_t anchor, bool forward) const;
    std::int64_t ticksOf(double units, std::int64_t anchor, bool forward) const;
    std::int64_t anchorTick(bool &forward) const;
    void showLength();
    void commitLength(bool evenUnchanged = false);
    void fillPresets();
    // The presets may be changed: kept by the application, and their file was read (else said why).
    bool presetsWritable();
    void withdrawReplace(); // Save is Save again, no taken name asked about
    juce::String replacing_; // the taken name Save asked about, now Replace
    std::vector<float> soundLevels(bool later) const;
    // The fade sides' edits as one prepared edit (none when nothing is to be written; `refusal` says why a
    // chosen side could not be), and the crossfade's ops (false, with `refusal`, when it cannot be written).
    std::optional<clip_edit::PreparedEdit> fadeSideEdits(std::string &refusal);
    // `covered` gets each clip side the crossfade writes (clip, fade in): those sides are the crossfade's.
    bool crossfadeOps(std::vector<OpRequest> &ops, std::vector<std::pair<std::int64_t, bool>> &covered,
                      std::string &refusal);
};
// The Overview is the root's child, not the view's: Live draws it across the track
// headers as well, up to the H and W buttons.
class ArrangementView final : public juce::Component {
  public:
    explicit ArrangementView(AdiRootComponent &);
    ~ArrangementView() override;
    void dismissPopups();
    void resized() override;
    void paint(juce::Graphics &) override;
    // Under the bar over the track names, Live's Set Locator, Previous and Next Locator buttons (Live 12
    // manual 6.4): where paint draws each, and where a click finds it.
    enum class TopButton { Set, Previous, Next };
    juce::Rectangle<float> topButton(TopButton) const noexcept;
    bool moveTabFocus(bool backwards, bool wrap);
    void mouseDown(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    void mouseMagnify(const juce::MouseEvent &, float) override;
    void mouseWheelMove(const juce::MouseEvent &, const juce::MouseWheelDetails &) override;
    // The colour of the track at `position` down the rows: its own, an index into Live's palette
    // (ADR-0211), else the colour of its place, as Live's auto-assigned colours.
    juce::Colour colourFor(std::size_t position) const;
    void frame(bool changed) noexcept;
    // Arrangement Record opens the preview. The writer's captured extent and peaks replace the
    // initial bounds, and the preview stays visible while the take is being added to the project.
    struct LiveTake {
        std::int64_t start = 0;
        std::vector<std::int64_t> tracks;
        std::shared_ptr<const engine::AudioRecordingPreview> preview;
        std::uint64_t capturedFrames = 0;
        bool landing = false;
    };
    void beginLiveTake(std::int64_t start, std::vector<std::int64_t> tracks);
    void setRecordingPreview(std::shared_ptr<const engine::AudioRecordingPreview>, std::uint64_t capturedFrames,
                             bool landing) noexcept;
    const std::optional<LiveTake> &liveTake() const noexcept { return liveTake_; }
    // A track's split line dragged to `height` (with `all`, Alt: every track). Returns how far the
    // track's height as shown stands from `height`: a folded zoomed track the drag unfolds comes
    // back at the zoom size, and the drag goes on from there.
    int dragTrackHeight(std::int64_t track, int height, bool all);
    // The zoomed automation lane's edge dragged: `height` sets the zoom size (resizeZoomedLane).
    void dragZoomedLane(int height);
    enum class Persist { Now, Debounced, OnRelease };
    void changed(Persist = Persist::Now);
    bool command(int);
    void fit(bool selection);
    // Live scrolls the lanes while a track, a clip or a selection is dragged to their edge: the mouse
    // at `y` within kScrollEdge of the lanes' top, or above it, scrolls up; near the foot, or the
    // lanes' bottom, down; with `sideways`, at `x` near the left or right edge, back or on. The
    // farther in, the faster. Points are the lanes' (the canvas's and the names'). True when the
    // view moved; a held mouse repeats the drag (beginDragAutoRepeat), so it keeps going.
    bool edgeScroll(int x, int y, bool sideways, bool upAndDown = true);
    static int edgeScrollStep(int position, int length) noexcept;
    static constexpr int kScrollEdge = 16, kAutoRepeatMs = 40;
    enum class SelectionPurpose { Edit, InsertMarker, ContextMenu };
    // Selects the clip or point. A context menu keeps an existing selection under the pointer.
    void select(int x, int y, bool snapToGrid = true, SelectionPurpose purpose = SelectionPurpose::Edit);
    // Whether a gesture with these keys snaps to the grid.
    bool snaps(const juce::ModifierKeys &) const noexcept;
    // Select one clip by identity: the accessible children's press action.
    void selectClip(std::int64_t track, std::int64_t clip);
    void dropMovedDevice(const juce::DragAndDropTarget::SourceDetails &);
    // Live's Select All (Ctrl/Cmd+A, manual §42.5): all the material, a time selection from the
    // earliest clip's start to the latest one's end across every track that holds clips; one clip
    // alone is selected as that clip. False, saying so, when there is nothing to select.
    bool selectAll();
    // Explicit positioning reveals the insert marker and locates the transport.
    void placeInsertMarker(std::int64_t tick, bool fromInsertMarker = false);
    // Update the selection and viewport for a command that already sends its own transport seek.
    void showInsertMarkerAt(std::int64_t tick);
    // Where Play starts, as Live's "Arrangement playback begins from the insert marker" and "at the
    // insert marker or active time selection" (Live 12 manual 6.3, 6.6): the start of the clips
    // selected as clips, the earliest of several; else the start of a time selection; else the
    // insert marker. locate() puts the transport's marker there (taken only while stopped).
    std::int64_t playStart() const;
    void locate();
    // Live's right-click menu for the track area and the headers.
    // The lanes' or a header's menu at `where`. `lane`: in Automation Mode, the envelope under the click, whose
    // Re-Enable Automation the lanes' menu ends with (AU-04).
    void contextMenu(juce::Point<int> where, bool header, const engine::AutomationLaneNode *lane = nullptr,
                     const std::function<void(juce::PopupMenu &)> &configure = {});
    void presentContextMenu(juce::Point<int> where, bool header, const engine::AutomationLaneNode *lane,
                            juce::PopupMenu menu);
    juce::PopupMenu contextMenuItems(bool header, const engine::AutomationLaneNode *lane = nullptr,
                                    std::optional<std::int64_t> pointerTick = std::nullopt);
    // Headless tests receive the menu and its hit context without opening a native popup.
    std::function<void(juce::Point<int>,bool,const engine::AutomationLaneNode *,const juce::PopupMenu &)> onContextMenu;
    bool selectionMenu(bool header);
    bool menuKeyChanged(bool isKeyDown, bool header);
#if JUCE_WINDOWS
    static constexpr int kMenuKey = 0x1005d; // JUCE's extended key bit and VK_APPS
#elif JUCE_LINUX || JUCE_BSD
    static constexpr int kMenuKey = 0xff67; // X11's XK_Menu
#endif
    // In Automation Mode, the Volume lane of the track at `y` that the engine plays, else null; a pointer into
    // the root's current snapshot, for use at once.
    const engine::AutomationLaneNode *automationLaneAt(int y) const;
    // A track header's menu: Insert Audio and MIDI Track; with a track selected, Rename, Delete, Group
    // and Ungroup, then Live's clip colour assignment and colour chooser (manual 8.1.1.3, 18.3).
    juce::PopupMenu headerMenu(std::int64_t contextTrack = 0, bool fromMixer = false);
    void addLaneMenu(juce::PopupMenu &, std::int64_t track);
    // The Auto Fades call-out for the song (no track) or one track; the one open, for a test.
    void showAutoFades(std::optional<std::int64_t> track);
    AutoFadesPanel *autoFadesPanel() const noexcept { return autoFades_.getComponent(); }
    // The fade editor for a side of the given clips' fades; the one open, for a test.
    void showFadeEditor(std::vector<std::int64_t> clips, bool in, std::optional<std::int64_t> pointer = std::nullopt);
    // A fade made where a clip had none takes the curve of the fade new fades start from (the fade editor's
    // presets), in the same ops: one step of Undo still.
    void startNewFadesFromChosen(std::vector<OpRequest> &ops) const;
    // The curve of the fade new fades start from, where one is chosen and the song can keep a curve.
    std::optional<engine::FadeShape> chosenNewFadeShape() const;
    FadeEditorPanel *fadeEditorPanel() const noexcept { return fadeEditor_.getComponent(); }
    // Copy a clip's volume curve onto other clips (sheet fades-3, 3; ADR-0273 d9), from the clip's menu under
    // "Volume Curve": laid from each clip's start, or fitted to each clip; one batch of `clip.setVolumeEnvelope`,
    // one step of Undo, and the Status Bar says how many points fell off the end. A clip that loops is refused,
    // since its line is not one stretch of the file in time.
    bool copyClipVolumeCurve(std::int64_t clip);
    bool pasteClipVolumeCurve(std::span<const std::int64_t> clips, clip_volume::CopyMode);
    bool hasCopiedClipVolumeCurve() const noexcept { return copiedVolumeCurve_.has_value(); }
    static bool supportsTakeLanes(const engine::TrackNode *track);
    bool toggleTakeLanes(std::int64_t track);
    bool insertTakeLane(std::int64_t track);
    bool toggleTakeAudition(std::int64_t track, std::int64_t lane);
    bool takeAuditioned(std::int64_t track, std::int64_t lane) const noexcept;
    struct TakeSelection {
        std::int64_t track, lane, start, end;
    };
    std::optional<TakeSelection> takeSelection;
    // The Arrangement's own selection takes over: the keys, the canvas and the Status Bar go with it.
    void releaseTakeSelection();
    bool copyTakeSelectionToMain(std::optional<std::int64_t> wholeAudioClip = std::nullopt);
    struct TakeHeaderTarget {
        std::int64_t track, lane; // lane 0 remembers a focused header whose lane disappeared
    };
    std::optional<TakeHeaderTarget> takeHeaderTarget;
    bool canDeleteTakeHeader() const;
    bool deleteTakeHeader();

    // The colour chooser's pick: the colour at `index` of Live's palette on every selected track, one
    // undo step ("Recolour Track").
    bool recolour(std::int64_t index);
    // Live's Assign Track Color to Grouped Tracks and Clips: the selected group's colour, its own or
    // the one its place gives it, on every track and clip it holds in one undo step.
    bool assignGroupColour(std::int64_t group = 0);
    // The colour index a track shows: its own, or the one its place in the arrangement gives it.
    std::int64_t colourIndex(std::int64_t track) const;
    // The lanes' menu's grid (§6.10): the adaptive and fixed widths by name, the one in use
    // ticked, then Triplet Grid and Snap to Grid.
    void addGridItems(juce::PopupMenu &);
    // Live's Follow (§6.2): brings the playhead at `tick` on screen, by page (it jumps to the
    // left edge once it leaves the lanes) or by scrolling (it stays in the middle). True when
    // the view moved.
    bool follow(std::int64_t tick, bool page) noexcept;
    // Paused by an edit, a sideways scroll or a click on the ruler; a click in the lanes or
    // the scrub area, or playback starting or stopping, starts it again.
    bool followPaused = false;
    // A track to scroll into sight once the next frame's rows hold it (a newly inserted one), or 0.
    std::int64_t revealTrack = 0;
    // The selected time signature marker's position (Live 12 manual 6.5), or -1. A click in the
    // lanes or on a track's title lets it go; Delete and Ctrl/Cmd+R act on it while it is selected.
    std::int64_t selectedMeter = -1;
    // The loop brace, selected by a press on it (Live 12 manual 6.6): the arrows act on it while it
    // is (§42.8), and a click in the lanes, on a title or on a marker lets it go.
    bool loopSelected = false;
    // The selected locator's marker id (Live 12 manual 6.4), or 0: Set reads Del, Delete and Ctrl/Cmd+R
    // act on it and the arrows move it while it is selected; a click in the lanes or on a title lets
    // it go.
    std::int64_t selectedLocator = 0;
    // Live's Select Loop (manual 6.6, §42.8; a click on the brace): a time selection over the loop
    // across every track shown.
    bool selectLoop();
    bool selectTimeRange(LoopRange);
    void dismissInlineEditors();
    const SnapshotReader &reader() const;
    std::map<std::int64_t, std::int64_t> auditionedTakes;

    // The audio clips' waveforms (N40): the document's cache, which the app and the tests give it;
    // without one, an audio clip is drawn as its colour and its name.
    WaveformCache *waveforms = nullptr;
    std::uint64_t waveformsSeen = 0;
    float waveformZoomScale() const noexcept;
    // Live 11's measures at 100 % (2026-10-27): the Overview with its margin, the beat
    // ruler with its numbers along its foot, the locator band, a dark gap, then the
    // lanes; the time ruler under them; a margin left of the time; the track header's
    // name column with the dark rule before it.
    static constexpr int kOverviewHeight = 20, kRulerHeight = 29, kScrubHeight = 24;
    static constexpr int kHeaderWidth = 95, kTimeRulerHeight = 18, kLaneGap = 7, kLeftMargin = 4;
    // One press of Alt/Option + or - on a zoomed lane's height, in units.
    static constexpr int kHeightStep = 16;
    // The Overview's row and where the lanes begin in this window: kOverviewHeight and
    // kTopHeight with the Overview shown, without its row when it is hidden (§42.1).
    int overviewHeight() const noexcept;
    int topHeight() const noexcept { return kTopHeight - kOverviewHeight + overviewHeight(); }
    // Where the lanes begin: below the Overview, the ruler and the scrub area.
    static constexpr int kTopHeight = kOverviewHeight + kRulerHeight + kScrubHeight + kLaneGap;
    // The track names' column for a span of names and lanes: Live's width, at most a third.
    static int headerWidth(int span) noexcept { return std::min(kHeaderWidth, span / 3); }
    // With the track controls on the left (the swap, ADR-0080), the names lead: names, a
    // gap of `controls` units the root fills with the track controls, then the lanes.
    void setNamesFirst(bool first, int controls);
    bool namesFirst() const noexcept { return namesFirst_; }
    ArrangementGeometry geometry;
    AdiRootComponent &root;
    ArrangementOverview overview;
    TimelineRuler ruler;
    ScrubArea scrub;
    TrackHeaderList headers;
    ArrangementCanvas canvas;
    ArrangementPlayhead playhead;
    std::uint64_t canvasPaints = 0;
    // Bitwig's project view: its menu of the whole project and its groups (the bar's Show opens it),
    // and the view chosen there, which the lanes, the track controls and the Mixer View all follow.
    // What fills in the project's tracks as the view sees them, in place, for each new snapshot
    // and when the menu opens; applied at once. The snapshot's rows by default (rowsFromSnapshot);
    // tests give it a tree.
    using TrackRows = std::function<void(const SnapshotReader &, std::vector<TrackRow> &)>;
    void setTrackRows(TrackRows);
    const TrackTree &tree() const noexcept { return tree_; }
    // For a new snapshot: the tree and the rows' order again, then what the chosen view and the
    // folded groups leave out; a group that is gone gives way to the whole project. A new
    // generation with the same rows allocates nothing.
    void applyView();
    // Auto-zoom's lane, as Bitwig 6 does it: an automation lane chosen by a click on its header or
    // in it is drawn at the zoom size instead of its track; choosing a track lets it go. The command
    // is AppCommands::AutoZoom (Shift+Z), which turns Auto-zoom on and off.
    void selectAutomationLane(std::int64_t track, const AutomationTarget &target);
    void clearLaneZoom();
    void cancelDrags();
    std::optional<std::pair<std::int64_t, AutomationTarget>> zoomedLane() const { return zoomLane_; }
    // An automation lane's height as drawn: the zoom size while Auto-zoom enlarges it, else its own.
    int laneHeight(std::int64_t track, const AutomationTarget &target, int height) const;
    // Where the zoomed automation lane stands down the lanes (the titles' and the canvas's y), from
    // its top to its bottom; none while no lane is zoomed. Its bottom edge resizes it, as a track's.
    std::optional<juce::Range<int>> zoomedLaneSpan() const;
    // Puts the zoomed lane's track and what its zoom adds into the geometry, after a choice or a
    // change of lanes; a lane that is gone or not shown gives the zoom back to the selected track.
    void syncLaneZoom();
    // Scrolls a track into sight (ArrangementGeometry::reveal) as the next frame will draw it: with
    // Auto-zoom, at the zoom size its selection gives it. True when the scroll moved.
    bool reveal(std::int64_t track, bool fully = true);
    // Folding a group hides its children. Folding an ordinary track collapses its row.
    void toggleFold(std::int64_t track);
    // Alt+U (§42.16): every track unfolded.
    void unfoldAll();
    // Where a row's name column begins: past a line in its group's colour for each group it sits
    // in, as Live's; the Arrangement sheet's lines, 4 wide at a step of 5, the row itself as wide as
    // its group's (DF-W25).
    static constexpr int kGroupBand = 5, kGroupLine = 4;
    // Shows `group`, everything inside it and Main; 0 for the whole project. Kept per window; a
    // selected track left out gives the selection to the first track shown.
    void chooseView(std::int64_t group);
    // The button's menu: the project, then its groups as a tree, as Bitwig's, then the ★ Reference
    // track's toggle.
    juce::PopupMenu projectViewMenu();
    // A selected track left out gives the selection to the first track shown.
    void firstShownIfHidden();
    void clearHiddenTakeState();

  private:
    juce::Component::SafePointer<AutoFadesPanel> autoFades_;
    std::unique_ptr<AutoFadesPanel> heldAutoFades_;
    juce::Component::SafePointer<FadeEditorPanel> fadeEditor_;
    std::unique_ptr<FadeEditorPanel> heldFadeEditor_;
    juce::Component::SafePointer<juce::AlertWindow> fadeLengthPrompt_;
    friend class ArrangementCanvas;
    juce::Rectangle<int> elapsedTimeRulerBounds() const noexcept;
    bool assignColourToClips(std::int64_t track, bool grouped);
    juce::PopupMenu clipFadeMenu(const engine::Snapshot &, std::span<const std::int64_t> selected, std::int64_t pointer);
    void enterFadeLength(clip_edit::FadeRelation, clip_edit::FadeEdge, std::vector<std::int64_t> clips);
    bool setClipFades(clip_edit::FadeRelation, clip_edit::FadeEdge, std::span<const std::int64_t> clips,
                      std::optional<clip_edit::TimePoint> length, std::int64_t pointer);
    clip_edit::FadeClipboard copiedFades_;
    struct CopiedVolumeCurve {
        clip_volume::Envelope points;
        clip_volume::CopyWindow window;
    };
    std::optional<CopiedVolumeCurve> copiedVolumeCurve_;
    std::string curvePasteNote_; // what the last paste said, taken back by the next
    juce::PopupMenu clipVolumeCurveMenu(const engine::Snapshot &, std::span<const std::int64_t> selected);
    std::optional<clip_edit::FadeChange> lastFade_;
    ValueSlider waveformZoom_;
    PaintedButton setLocator_{"Set Locator"}, previousLocator_{"Previous Locator"}, nextLocator_{"Next Locator"};
    PaintedButton loopRegion_{"Loop/Punch-Recording Region"};
    bool deleteLocator_ = false;
    std::optional<LiveTake> liveTake_;
    bool hadLiveMidiTake_ = false;
    std::optional<std::pair<std::int64_t, AutomationTarget>> zoomLane_;
    void refreshTree();
    TrackRows trackRows_;
    // What the chosen view and the folded groups leave out, from the tree as it is.
    void leaveOut();
    TrackTree tree_;
    // The menu's own look, Bitwig's; a menu keeps only a weak reference to it.
    std::unique_ptr<juce::LookAndFeel_V4> menuLook_;
    bool namesFirst_ = false;
    [[maybe_unused]] bool menuKeyHeld_ = false; // read only where JUCE reports the Menu key (Windows, X11)
    int controlsGap_ = 0;
    std::optional<TopButton> pressedTopButton_;
    std::optional<float> elapsedTimeRulerDragX_;
    bool elapsedTimeRulerMoved_ = false; // past the shared drag threshold (movedPastSlop)
};
} // namespace adi::ui
