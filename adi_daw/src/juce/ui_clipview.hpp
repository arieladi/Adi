// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Clip View and its editors (STEP-7-PLAN 7.7; Live 12 manual ch. 8 "Clip View" and ch. 10
// "Editing MIDI"), approved as pictured on 16 November 2026 (ADR-0240).
//
// It reads the selected clip through `engine::readClipDetails` (N32), on the message thread, when
// the selection or the project's generation moves; it keeps that value until the next move and
// nothing else. Every change it makes is an op through the root's submitter.
#pragma once
#include "adi/audio/warp.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/engine/clip_details.hpp"
#include "adi/ui/arrangement_geometry.hpp"
#include "adi/ui/clip_edits.hpp"
#include "adi/ui/lane_shapes.hpp"
#include "adi/ui/note_edits.hpp"
#include "adi/ui/note_filters.hpp"
#include "adi/ui/note_geometry.hpp"
#include "adi/ui/scales.hpp"
#include "adi/ui/snapshot_reader.hpp"
#include "adi/ui/window_state.hpp"
#include "ui_arrangement.hpp"
#include "ui_clip_controller.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
namespace adi::ui {
class AdiRootComponent;
class ClipViewPanel;
class MidiToolPanel;

// Another selected clip of the same kind as the clip being edited (manual 8.13, 10.8).
struct ClipLayer {
    engine::ClipDetails details;
    juce::Colour colour;
    bool warped = false;
    std::string warpMode = {};
    std::optional<engine::AudioMediaIdentity> media = {};
    std::optional<bool> ramMode = {};
};

// Live's MIDI Note Editor (manual 10.1): the time ruler along the top, the note ruler with its
// piano keys down the left, the key tracks with the clip's notes, and the Velocity lane below.
class NoteEditor final : public juce::Component {
  public:
    explicit NoteEditor(ClipViewPanel &);
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;
    void focusGained(FocusChangeType) override;
    void paint(juce::Graphics &) override;
    void resized() override;
    void visibilityChanged() override;
    void mouseWheelMove(const juce::MouseEvent &, const juce::MouseWheelDetails &) override;
    void mouseMagnify(const juce::MouseEvent &, float factor) override;
    // Editing (manual 10.4 to 10.6): a double-click adds a note or deletes the one under it; a
    // drag moves the selected notes, or their start or end edges; a drag in the Velocity lane
    // changes their velocities; a drag from empty space selects. Each gesture is one undo step.
    void mouseDown(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    void mouseDoubleClick(const juce::MouseEvent &) override;
    void mouseEnter(const juce::MouseEvent &) override;
    void mouseMove(const juce::MouseEvent &) override;
    void mouseExit(const juce::MouseEvent &) override;
    void modifierKeysChanged(const juce::ModifierKeys &) override;
    void focusLost(FocusChangeType) override;
    // Delete, the arrows (with Shift: an octave, or the length), Ctrl/Cmd+A, Esc, and 0 to
    // deactivate (manual 10.5).
    bool keyPressed(const juce::KeyPress &) override;
    juce::TextButton &previewButton() noexcept { return preview_; }
    bool keySounding(int key) const noexcept;
    static constexpr int kKeysWidth = 44, kRulerHeight = 18, kVelocityHeight = 56;
    static constexpr int kScrubHeight = 10;
    // The lane's height (manual 10.1: the divider between the key tracks and the lanes drags to
    // resize them): never lower than its header needs, and it leaves the key tracks four rows.
    static constexpr int kLaneFloor = 50, kKeysFloor = 48;
    int laneHeight() const noexcept { return laneHeight_; }
    void setLaneHeight(int height);
    // The divider's grip: a few pixels about the line above the lane.
    juce::Rectangle<int> laneDivider() const noexcept;
    // A batch from outside the editor's own gestures (the Pitch and Time panel): one undo step.
    bool apply(NoteEdit edit) { return commit(std::move(edit)); }
    using Build = std::function<NoteEdit(const engine::ClipDetails &, const std::vector<std::uint64_t> &)>;
    bool applyAcross(const Build &build) { return commit(across(build)); }
    // The trim tool (ADR-0241 d2, from Cubase's Trim tool; the header's switch): a stroke down
    // across notes cuts each one it crosses where the stroke is, on the grid; one undo step.
    bool trimMode() const noexcept { return trimMode_; }
    void setTrimMode(bool);
    // The lengths the stroke held now would leave, by note.
    const std::vector<std::pair<std::uint64_t, std::int64_t>> &trimmedLengths() const noexcept { return trimPreview_; }
    // The handles on two or more selected notes' velocities (ADR-0241 d2, from Cubase's controller
    // event editor): tilt from the left end or the right, scale, compress. A drag shows the result
    // while held; one undo step. None while a line tool is chosen or fewer than two are selected.
    juce::Rectangle<int> handleBox(LaneHandle) const noexcept;
    LaneHandle handleAt(juce::Point<int>) const noexcept;
    // The Velocity lane's line tools (ADR-0241 d2, from Cubase's Line tool): with a shape chosen, a
    // stroke across the lane gives every note under it the shape's value there, shown while held,
    // one undo step. Pointer is Live's lane: a marker is dragged. The chooser is in the lane's label.
    LaneShape laneShape() const noexcept { return shape_; }
    void setLaneShape(LaneShape);
    juce::Rectangle<int> shapeBox() const noexcept;
    juce::PopupMenu shapeMenu() const;
    bool chooseShape(int item);
    // The velocities the stroke held now would write, by note.
    const std::vector<std::pair<std::uint64_t, int>> &shapedVelocities() const noexcept { return shapePreview_; }
    // The Velocity lane as Live's (manual 10.5.12). A marker dragged takes the selected markers with
    // it; one that reaches the top or the bottom stays there while the others catch up, so a drag to
    // an end and back gives them all one value. Shift and a click adds a marker to the selection or
    // takes it out. Alt (Cmd on the Mac) and a vertical drag on a selected note changes velocity
    // from the notes. Digits typed with notes selected, then Enter, set their velocity. Ctrl/Cmd+up
    // and down change it by 10. Adding Shift grows the selection. The lane's header reads the selected notes' value,
    // or their range, or what is being typed. With Draw Mode on, a stroke in the lane gives the
    // notes of each grid step it crosses the value under the pointer: the selected ones only when
    // some are selected; with snapping bypassed, the one marker under the pointer.
    juce::String velocityReadout() const;
    // The editor's context menu (manual 10.5.2 and on: Live names these commands in the Edit menu
    // and the editor's own menu). A right-click on a note that is not selected selects it first.
    // Every entry is a command the editor already has; one that cannot act now is greyed.
    enum ContextItem {
        kCut = 1, kCopy, kPaste, kDuplicate, kDelete, kDeactivate, kSelectAll, kInvertSelection, kQuantize, kQuantizeSettings,
        kSplit, kJoin, kCrop, kDuplicateTime, kDeleteTime, kInsertTime, kDuplicateLoop, kFoldToNotes, kFoldToScale, kHighlightScale,
        kFitToRange, kPlayAll, kPlayOne, kUngroupNotes, kSwapLane,
        kGridItems = 1000
    };
    // Note spelling (manual 10.6): chosen from the piano ruler's own menu, a right-click on the
    // piano; the piano's names, the Pitch and Time range and the Status Bar follow it. Items 1 to 5:
    // Sharps, Flats, Sharps and Flats, Auto, MIDI Note Numbers.
    NoteSpelling spelling = NoteSpelling::Sharps;
    std::string named(int key) const;
    juce::PopupMenu spellingMenu() const;
    bool chooseSpelling(int item);
    // Whether the editor is the view in use: it has the keyboard. The window's Edit menu then acts
    // on its notes, as the same commands' keys do. A headless test, whose components never hold the
    // keyboard, says which through `contextOverride`.
    bool hasContext() const;
    std::optional<bool> contextOverride;
    // One command of the editor as a menu shows it now: its words, whether it can act, whether it is
    // ticked. The editor's own menu and the window's Edit, View and Options menus read the same entry.
    struct ContextEntry {
        juce::String text;
        bool enabled = true, ticked = false;
    };
    ContextEntry contextEntry(int item) const;
    juce::PopupMenu contextMenu() const;
    bool chooseContextItem(int item);
    // What a right-click does before its menu opens: a note under it that is not selected is selected.
    void contextClick(juce::Point<int> at);
    // MIDI Note Stretch (manual 10.5.6). With two or more notes selected, or time selected over
    // notes, a pair of markers hangs under the ruler at the selection's start and end. One dragged
    // stretches the notes in proportion, the other staying; dragged past the other it mirrors them.
    // A drag begun between the two moves a marker of its own: what lies before it and what lies
    // after it stretch to meet it, and nothing outside the pair moves. On the grid unless snapping
    // is bypassed; shown while held; one undo step.
    enum class StretchPart { None, Start, End, Middle };
    std::optional<std::pair<std::int64_t, std::int64_t>> stretchSpan() const;
    StretchPart stretchPartAt(juce::Point<int>) const;
    // The markers' own strip, between the ruler and the key tracks, as Live's marker row.
    static constexpr int kStretchHeight = 8;
    juce::Rectangle<int> stretchArea() const noexcept;
    // Getting about, as Live's (manual 8.7, 10.2). W fits the shown clips to the editor's width, H
    // the notes to its height; + and - zoom in time around the time selection, the insert marker
    // or the middle; Page Up and Down scroll an octave, with Shift a key track, with Ctrl/Cmd a
    // page sideways. A drag on the time ruler away from its handles scrolls sideways and zooms up
    // and down; a drag on the piano scrolls it and, sideways, zooms the key tracks; a double-click
    // on either zooms to the selection, or to the notes. Ctrl/Cmd+1 to 5 are the editing grid's
    // keys, on the editor's own grid: narrower, wider, triplets, snapping, fixed. While the song
    // plays with Follow on, the editor turns its page with the playhead; a scroll or an edit pauses it.
    void fitWidth();
    void fitHeight();
    void zoomTime(bool in);
    void gridKey(int key);
    // Note colours (ADR-0242 d1, N1; from Cubase's event colours): what the edited clip's notes
    // are coloured by. Clip is Live's, the clip's colour paler as the velocity falls, and the
    // default. Velocity runs from blue for the softest to red for the loudest; Pitch gives each of
    // the twelve pitches its colour in every octave; Channel each MIDI channel; Degree each degree
    // of the clip's scale, with the notes outside it dark grey. A deactivated note is grey in all.
    enum class NoteColours { Clip, Velocity, Pitch, Channel, Degree };
    static constexpr std::array<const char *, 5> kNoteColourNames = {"Clip", "Velocity", "Pitch", "Channel", "Degree"};
    NoteColours noteColours = NoteColours::Clip;
    juce::Colour noteFill(const engine::ClipNote &) const;
    // What the Status Bar reads while notes are selected (manual 3.2; as measured on Live): their
    // time in the song from the first one's start to the last one's end with its length, their
    // pitch, velocity and probability, each as a value or a range; or the editor's time selection.
    // Empty with neither. `statusStamp` changes whenever that text would: read each frame, it
    // allocates nothing.
    juce::String statusText(const std::vector<textproj::Meter> &meters) const;
    std::uint64_t statusStamp() const noexcept;
    juce::Rectangle<int> readoutBox() const noexcept;
    // Draw Mode (manual 10.4.1; B, and the header's switch): a drag across empty space draws a
    // note at each grid step, one undo step for the stroke; a click on a note deletes it. With
    // Pitch Lock (Display & Input) a stroke stays on the key it began on; off, it draws a melody
    // freehand across the keys. Alt draws the other way. Drawn back, a stroke takes its steps back.
    bool drawMode() const noexcept { return drawMode_; }
    void setDrawMode(bool);
    // The grid steps the stroke held now would draw, as source ticks.
    std::vector<std::int64_t> drawnSteps() const;
    // Those steps with the key each would draw on.
    std::vector<DrawnStep> drawnMelody() const;
    // Whether the stroke held now keeps to its first key.
    bool strokeLocked() const noexcept { return lockedStroke_; }
    // Fold to Notes (manual 10.2; F): only the key tracks that hold notes. It follows the notes as
    // they change, and unfolds for a clip with none.
    bool folded() const noexcept { return folded_; }
    void setFold(bool);
    // Scale Mode in the editor (manual 10.6), while the clip holds a scale of its own: the scale's
    // keys are tinted on the piano. Highlight Scale (K; applied to every clip) tints their key
    // tracks too and marks the root. Fold to Scale (G) shows only the scale's key tracks and those
    // that hold notes; Fold to Notes, when on, has the say.
    bool scaleOn() const noexcept;
    bool scaleFolded() const noexcept { return scaleFolded_; }
    void setScaleFold(bool);
    bool highlightScale = false;
    // Z zooms to the selected notes, or to all of them; X goes back (manual 10.2).
    void zoomToNotes();
    void zoomBack();
    // Live's Duplicate on the selected notes (Ctrl/Cmd+D): copies right after them, selected.
    bool duplicate();
    // Whether a drag of notes, let go now, would copy them: Ctrl (Alt/Option on the Mac) is held.
    bool copying() const noexcept { return copying_; }
    // Moves the playhead: called on the window's frame.
    void frame();
    ArrangementPlayhead playhead;
    // Quantize (manual 10.5.11; Ctrl/Cmd+U): the selected notes' starts, or every note's, to the
    // editor's grid. Split and Chop (10.5.8; Ctrl/Cmd+E): with no note selected, every note under
    // the insert marker is cut there; with notes selected, each is cut at the grid lines crossing it.
    // Join (Ctrl/Cmd+J): the selected notes of each key become one. One undo step each.
    bool quantize();
    bool quantize(QuantizeSettings);
    bool splitOrChop();
    bool join();
    // Fit to Time Range (manual 10.5.5; Ctrl/Cmd+Alt+J): the selected notes begin and end with the
    // time selection or, with no time selected, with the span the selected notes cover together.
    // With time selected and no note selected, the edited clip's notes that begin in it.
    bool canFitToRange() const;
    bool fitToRange();
    // Time inside the clip (manual 10.7), one undo step each. Crop Clip (Ctrl/Cmd+Shift+J): the
    // notes outside the time selection go, or with none those outside the loop, and with the loop
    // off those outside the Start and End markers; a crossing note is cut at the edge, but kept
    // whole with the loop off, as measured on Live. With time selected: Duplicate Time
    // (Ctrl/Cmd+Shift+D), Delete Time (Ctrl/Cmd+Shift+Delete) and Insert Time (Ctrl/Cmd+I); the
    // clip's markers and loop stay. With the loop brace selected, Ctrl/Cmd+D is Duplicate Loop: the
    // loop twice as long, its notes copied, later notes moved on, and the editor zoomed out to show it.
    bool crop();
    enum class TimeCommand { Duplicate, Delete, Insert };
    bool timeCommand(TimeCommand);
    bool duplicateLoop();
    // The insert marker (manual 10.5.2): a click on empty space puts it there, on the grid; Paste
    // lands on it. In the song's time; none until a click, and then Paste lands at the clip's start.
    std::optional<std::int64_t> insertMarker() const noexcept { return insert_; }
    // The ruler's handles (manual 8.8, 8.9). The loop brace along its top: an end dragged changes
    // the loop's start or length, the bar dragged moves it. The clip's Start and End markers along
    // its foot, dragged. On the grid, shown while held, one undo step at the release. A press
    // selects the brace or the marker, and the arrows are then its own: for the brace, left and
    // right nudge it by the grid, up and down move it by its length, and with Ctrl/Cmd left and
    // right shorten or lengthen it and up and down double or halve it, as the Arrangement's brace;
    // for a marker, left and right move it by the grid, and with Alt/Option both markers together.
    enum class RulerPart { None, LoopStart, LoopEnd, Loop, StartMarker, EndMarker };
    RulerPart rulerPartAt(juce::Point<int>) const noexcept;
    RulerPart rulerSelection() const noexcept { return picked_; }
    bool hasRulerDrag() const noexcept;
    bool cancelRulerDrag();
    // Where a marker stands in the ruler, as shown: the Start marker, or the End marker.
    int markerX(bool end) const noexcept;
    // The time selection (manual 10.5.2): from the insert marker to where a drag across empty space,
    // or Shift and the arrows, took its other end. In the song's time, the earlier end first; none
    // while it is a point. Enter swaps between it and the notes that begin inside it; Esc, a click
    // outside, or an arrow collapses it. Split cuts at its two edges; Paste lands on its start; Z
    // zooms to it.
    std::optional<std::pair<std::int64_t, std::int64_t>> timeSelection() const noexcept;
    void selectTime(std::int64_t from, std::int64_t to);
    bool toggleTimeAndNotes();
    // SC-233: with time selected and no note, the edited clip's notes that begin in it, which Cut,
    // Copy, Delete and Duplicate act on (Copy counts them from the selection's start, and Duplicate
    // copies them to the time after it, which it then selects); empty otherwise.
    std::vector<std::uint64_t> notesInTime() const;
    // Every note that was not selected, and none that was (Ctrl/Cmd+Shift+A).
    void invertSelection();
    // Cut, Copy and Paste of notes (manual 10.5.4; Ctrl/Cmd+X, C, V): the selected notes of every
    // shown clip are copied with their places in the song; Paste puts them into the edited clip at
    // the insert marker, the earliest on it, selected; one undo step.
    bool copySelected();
    bool hasNoteCopy() const;
    bool cutSelected();
    bool paste();
    // With several clips shown and Focus off, notes of the other clips can be selected too (a drag
    // from empty space, Ctrl/Cmd+A, Shift and a click), and a drag, the arrows, Delete, 0 and
    // Duplicate act on every selected note of every clip, as one undo step (manual 10.8).
    const std::vector<std::uint64_t> &selectedIn(std::int64_t clip) const noexcept;
    bool anySelected() const noexcept;
    // When another clip becomes the edited one, each clip keeps its own selected notes.
    void rehome(std::int64_t from, std::int64_t to);
    // A note of another shown clip as it is drawn while a drag is held.
    engine::ClipNote shownIn(const engine::ClipNote &, std::int64_t clip) const noexcept;
    // The selected notes, by id: this view's own, kept while the notes exist.
    const std::vector<std::uint64_t> &selected() const noexcept { return selected_.ids(); }
    bool isSelected(std::uint64_t id) const noexcept;
    void select(std::vector<std::uint64_t> ids);
    // Drops the selected notes the clip no longer holds: called when the clip is read again.
    void prune();
    // The note under a point, the one drawn last on top, and the part of it there.
    const engine::ClipNote *noteAt(juce::Point<int>, NotePart *part = nullptr) const noexcept;
    // A note as it is drawn: while a drag is held, where the drag would put it.
    engine::ClipNote shown(const engine::ClipNote &) const noexcept;
    // The editing grid's step, in ticks.
    std::int64_t gridTicks() const noexcept;
    // Time on the arrangement's own axis, with the editor's own zoom, scroll and grid.
    ArrangementGeometry time;
    KeyTracks keys;
    // The key tracks, and the Velocity lane under them, in this component.
    juce::Rectangle<int> notesArea() const noexcept;
    juce::Rectangle<int> velocityArea() const noexcept;
    juce::Rectangle<int> chanceArea() const noexcept;
    void showNoteLanes(bool velocity, bool chance);
    bool groupNotes(int item);
    juce::String chanceReadout() const;
    juce::Rectangle<int> rulerArea() const noexcept;
    juce::Rectangle<int> scrubArea() const noexcept;
    juce::Rectangle<int> keysArea() const noexcept;
    // The loop brace in the time ruler (manual 8.2.2): its left and right edge in this component;
    // none for a clip with no loop window.
    std::optional<juce::Range<int>> loopBrace() const noexcept;
    // Multi-clip editing (manual 10.8): while several clips are shown, a loop bar for each sits above
    // the time ruler in the clip's colour, the edited clip's first. A click on another clip's bar, or
    // on one of its notes, makes that clip the one being edited.
    static constexpr int kLoopBarHeight = 7;
    int barsHeight() const noexcept;
    juce::Rectangle<int> loopBar(std::size_t index) const noexcept;
    // The other clip whose loop bar or note is at a point, and that note; 0 for none.
    std::int64_t otherClipAt(juce::Point<int>, std::uint64_t *note = nullptr) const noexcept;
    // A note of any shown clip, placed through that clip's own position and start marker.
    std::optional<NoteBox> boxOf(const engine::ClipNote &, const engine::ClipDetails &) const noexcept;
    // A note's box in this component; none while Fold hides its key.
    std::optional<NoteBox> boxOf(const engine::ClipNote &) const noexcept;
    // Opens on a clip: its whole length across the editor, its notes in view (manual 10.2).
    void showClip();
    void cancelDrags();
    // Where this component draws text, for a picture that masks it (each platform's fonts differ).
    std::vector<juce::Rectangle<int>> textAreas() const;

  private:
    // Selection order determines the keyboard anchor and the order handed to edits.
    // Use the index for membership without rebuilding it in paint or while dragging.
    class Selection {
      public:
        const std::vector<std::uint64_t> &ids() const noexcept { return ids_; }
        bool contains(std::uint64_t id) const noexcept { return index_.contains(id); }
        bool empty() const noexcept { return ids_.empty(); }
        std::size_t size() const noexcept { return ids_.size(); }
        void set(std::vector<std::uint64_t>);
        void replaceBand(const std::vector<std::uint64_t> &base, std::vector<std::uint64_t> &hits);
        void add(std::uint64_t);
        void erase(std::uint64_t) noexcept;
        void erase(const std::vector<std::uint64_t> &) noexcept;
        void clear() noexcept;
        void prune(const engine::ClipDetails *) noexcept;

      private:
        std::vector<std::uint64_t> ids_;
        // The values mark the IDs to keep during prune or a band update.
        std::unordered_map<std::uint64_t, bool> index_;
    };
    enum class Drag { None, Move, Start, End, Velocity, Chance, Deviation, ChanceSize, Band, Draw, Shape, Trim, Handle, Ruler, LaneDraw, Zoom, Keys, Stretch, LaneSize };
    juce::TextButton preview_{"Preview"};
    std::array<std::uint64_t, 2> soundingKeys_{};
    bool pianoPreviewHeld_ = false;
    void audition(std::int64_t track, int key, int velocity = 100, bool held = false);
    bool copyOrCutSelected(bool cut);
    bool deleteSelectedNotes();
    bool deactivateSelectedNotes();
    void selectAllNotes();
    void auditionSelected();
    friend class ClipViewPanel;
    void releasePianoPreview();
    int laneHeight_ = kVelocityHeight, laneFrom_ = 0;
    // A stretch held: which marker, the pair as it was and the place grabbed, where the marker is
    // now (all in the song's ticks), and the notes it carries.
    StretchPart stretchPart_ = StretchPart::None;
    std::int64_t stretchA_ = 0, stretchB_ = 0, stretchP_ = 0, stretchNow_ = 0;
    Selection stretchNotes_;
    std::map<std::int64_t, Selection> stretchOtherNotes_;
    std::size_t selectedNoteCount() const noexcept;
    std::vector<std::uint64_t> stretchTargets() const;
    std::int64_t stretchMap(std::int64_t songTick) const noexcept;
    // A drag on the time ruler or the piano: where the pointer last was, and the zoom's count.
    juce::Point<int> viewLast_;
    int zoomFrom_ = 0;
    // A velocity drag: the value the pointer last stood for, and whether it began on a note.
    int velocityLast_ = 0;
    juce::Point<int> laneLast_;
    bool velocityByNote_ = false;
    juce::String typedVelocity_;
    bool velocityLane_ = true, chanceLane_ = false, chanceFocus_ = false, lastPlayOne_ = false;
    int chanceHeight_ = kVelocityHeight;
    bool laneMenu_ = false;
    bool resizeNoteLane(const juce::MouseEvent&, float factor);
    using VariationValues = std::vector<std::pair<std::uint64_t,int>>;
    bool applyVariation(const VariationValues&, bool chance);
    std::vector<const engine::ClipNote*> chanceTargets(bool allIfEmpty = false) const;
    const engine::ClipNote* markerAt(juce::Point<int>, bool chance) const;
    int chanceAt(int y) const;
    void changeChance(int value, bool relative);
    void beginVelocityDrag(bool byNote);
    void velocityDrag();
    void laneDrawStroke(const juce::ModifierKeys &);
    RulerPart picked_ = RulerPart::None, rulerDrag_ = RulerPart::None, priorPicked_ = RulerPart::None;
    std::int64_t rulerClip_ = 0;
    std::uint64_t rulerGeneration_ = 0;
    // While a ruler handle is held: the loop's start and length, or the marker, in the clip's ticks.
    std::optional<std::pair<std::int64_t, std::int64_t>> loopPreview_;
    std::optional<std::int64_t> markerPreview_;
    void rulerDrag(const juce::ModifierKeys &);
    bool rulerKey(const juce::KeyPress &);
    void shapeStroke();
    void trimStroke(const juce::ModifierKeys &);
    void handleDrag();
    juce::Rectangle<int> selectedVelocityFrame() const noexcept;
    juce::Rectangle<int> handleBox(LaneHandle, juce::Rectangle<int> frame) const noexcept;
    struct MultiEdit {
        NoteEdit edit;
        std::vector<std::pair<std::int64_t, std::vector<std::uint64_t>>> otherSelect;
    };
    bool commit(NoteEdit);
    bool commit(MultiEdit);
    MultiEdit across(const Build &) const;
    engine::ClipNote dragged(const engine::ClipNote &) const noexcept;
    const Selection *selectionFor(std::int64_t clip) const noexcept;
    Selection &otherSelection(std::int64_t clip);
    bool snapping(const juce::ModifierKeys &) const noexcept;
    ClipViewPanel &panel;
    void updateTimeBounds() noexcept;
    bool fitPending_ = false;
    mutable std::vector<juce::Rectangle<int>> labels_;
    Selection selected_;
    std::vector<std::uint64_t> bandBase_, bandHits_;
    std::map<std::int64_t, Selection> otherSelected_, otherBandBase_;
    std::optional<std::int64_t> insert_, head_;
    std::optional<std::pair<std::int64_t, std::int64_t>> selectedNoteSpan() const;
    std::optional<std::int64_t> wheelZoomAnchor() const;
    // The insert marker, or with `extend` the time selection's moving end, put at `at` and kept in view.
    void placeMarker(std::int64_t at, bool extend);
    juce::String reading() const;
    // Ctrl/Cmd+Shift+Up/Down grows the selection in time. Alt+Up/Down walks notes.
    // Alt+Left/Right nudges by one pixel. Alt+Shift+Left/Right extends on a key or to an edge.
    bool walk(bool sideways, bool forward, bool extend);
    Drag drag_ = Drag::None;
    bool pastSlop_ = false; // the press has moved past the shared drag threshold (movedPastSlop)
    std::optional<juce::Point<int>> hover_;
    juce::ModifierKeys hoverMods_;
    bool scrubGestureAt(juce::Point<int>, const juce::ModifierKeys &) const;
    juce::MouseCursor::StandardCursorType cursorAt(juce::Point<int>, const juce::ModifierKeys &) const;
    void updateCursor();
    bool copying_ = false, folded_ = false, drawMode_ = false, scaleFolded_ = false;
    // The key tracks shown, after either fold or none.
    void refold();
    std::map<int, std::string> drumNames_;
    int drawKey_ = 0;
    // A freehand stroke: the key it crossed at each grid step it passed, by the step's song tick.
    bool lockedStroke_ = true;
    std::map<std::int64_t, int> melody_;
    std::int64_t lastStep_ = 0;
    void drawFreehand();
    // The grid lines from the one at or before `from` to `to`, in the song's time.
    std::vector<std::int64_t> gridLines(std::int64_t from, std::int64_t to) const;
    LaneShape shape_ = LaneShape::Pointer;
    LaneHandle handle_ = LaneHandle::None;
    bool trimMode_ = false;
    std::vector<std::pair<std::uint64_t, std::int64_t>> trimPreview_;
    std::vector<std::pair<std::uint64_t, int>> shapePreview_;
    std::map<std::int64_t, std::vector<std::pair<std::uint64_t, int>>> otherShapePreview_;
    juce::Point<int> from_, to_;
    // The press is anchored to the content while the edge under the pointer scrolls.
    double dragLeft_ = 0, dragScale_ = 1;
    int dragScrollY_ = 0;
    std::int64_t dragStartTick_ = 0;
    std::optional<int> dragStartKey_;
    bool dragAutoRepeat_ = false;
    double dragAnchorX() const noexcept;
    juce::Point<int> dragAnchorPoint() const noexcept;
    double dragDistanceTicks() const noexcept;
    void scrollDrag(juce::Rectangle<int> area);
    void updateDrag(const juce::MouseEvent &, bool scroll);
    std::int64_t dragTicks_ = 0;
    int dragKeys_ = 0, dragRows_ = 0;
    int clampedRowDelta(int rowDelta) const noexcept;
    int steppedKey(int key, int rowDelta) const noexcept;
    std::uint64_t anchor_ = 0;
    double smoothKeyHeightWheel_ = 0.;
};

// Live's Sample Editor (manual 8.1.3): the clip's audio on the time ruler.
class SampleEditor final : public juce::Component {
  public:
    explicit SampleEditor(ClipViewPanel &);
    ~SampleEditor() override;
    void dismissPopups();
    void paint(juce::Graphics &) override;
    void resized() override;
    void visibilityChanged() override;
    bool keyPressed(const juce::KeyPress &) override;
    bool command(int id);
    bool canQuantize() const noexcept;
    bool hasSelectedWarpMarker() const noexcept;
    bool hasMarkerDrag() const noexcept;
    bool cancelMarkerDrag();
    bool deleteWarpMarker();
    void cancelDrags();
    juce::PopupMenu warpContextMenu();
    bool chooseWarpContextItem(int);
    std::function<void(juce::Point<int>)> onWarpContextMenu;
    void mouseDown(const juce::MouseEvent &) override;
    void mouseDoubleClick(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    void mouseWheelMove(const juce::MouseEvent &, const juce::MouseWheelDetails &) override;
    void mouseMagnify(const juce::MouseEvent &, float factor) override;
    static constexpr int kRulerHeight = 18, kScrubHeight = 9, kMarkerHeight = 9;
    ArrangementGeometry time;
    juce::Rectangle<int> waveArea() const noexcept;
    void showClip();
    void updateSource();
    double sourceBpm() const noexcept;
    void frame();
    std::optional<std::int64_t> insert() const noexcept { return insert_; }
    bool playFromInsert();
    std::int64_t sourceTick(std::int64_t arrangementTick) const noexcept;
    std::pair<std::int64_t, std::int64_t> sourceRange(std::int64_t from, std::int64_t to) const;
    ArrangementPlayhead playhead;

  private:
    friend class ClipViewPanel;
    enum class Drag { None, Ruler, Start, End, LoopStart, LoopEnd, Loop, WarpMarker, SourceRange };
    ClipViewPanel &panel;
    bool fitPending_ = false, fitWaveHeight_ = false, warpDeleteActive_ = false;
    bool warpMarkerKey(bool right, bool select);
    bool inWarpSelection(const WarpMarker &) const noexcept;
    void syncWarpDeleteCommand();
    std::int64_t sourceEnd_ = 0, downTick_ = 0, original_ = 0, preview_ = 0;
    std::uint64_t waveformsSeen_ = 0;
    std::int64_t gestureClip_ = 0;
    std::uint64_t dragGeneration_ = 0;
    Drag drag_ = Drag::None;
    juce::Point<int> last_;
    bool pressMoved_ = false; // the press has moved past the shared drag threshold (movedPastSlop)
    std::optional<std::int64_t> insert_;
    std::optional<std::pair<std::int64_t, std::int64_t>> sourceRange_;
    std::optional<std::int64_t> wheelZoomAnchor() const noexcept;
    std::vector<WarpMarker> markers_;
    std::optional<std::int64_t> selectedWarpFrame_, warpContextTick_;
    bool markerRegionSelected_ = false, priorRegionSelected_ = false;
    bool markerPressed() const noexcept;
    juce::Rectangle<int> warpMarkerArea() const noexcept;
    std::int64_t reflectWarpTick(std::int64_t tick) const noexcept;
    const WarpMarker *warpMarkerAt(int x) const noexcept;
    std::shared_ptr<const std::vector<std::uint64_t>> transients();
    double setTempo() const noexcept;
    std::int64_t suggestedLoopBars(bool selection) const noexcept;
    bool warpAsLoop(bool selection, std::int64_t bars);
    void chooseLoopLength(bool selection);
    juce::Component::SafePointer<juce::AlertWindow> loopLengthPrompt_;
    juce::Rectangle<int> scrubArea() const noexcept;
    bool playFromSource(std::int64_t tick);
    std::int64_t sourceSecondsToTicks(double seconds) const noexcept;
    double sourceTicksToSeconds(std::int64_t ticks) const noexcept;
    std::int64_t playheadTick(std::int64_t arrangementTick) const;
    std::int64_t startMarker() const noexcept;
    std::int64_t endMarker() const noexcept;
    double frameAt(std::int64_t source, double rate, const engine::AudioClipSource &) const noexcept;
    std::int64_t tickAt(int x, const juce::ModifierKeys &) const noexcept;
};

// The Clip View: the clip's title bar with its activator, name and colour; the Main panel with the
// clip's properties; and the editor for its kind (manual 8.1).
class ClipViewPanel final : public juce::Component,
                            public juce::FileDragAndDropTarget,
                            public juce::DragAndDropTarget {
  public:
    explicit ClipViewPanel(AdiRootComponent &);
    ~ClipViewPanel() override;
    void dismissPopups();
    // Follows the selected clip and the project; called on the window's frame.
    void frame(const SnapshotReader &);
    void paint(juce::Graphics &) override;
    void paintOverChildren(juce::Graphics &) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress &) override;
    void focusPanel();
    void focusGained(FocusChangeType) override { repaint(); }
    void focusLost(FocusChangeType) override { repaint(); }
    void mouseDown(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    bool isInterestedInFileDrag(const juce::StringArray &) override;
    void filesDropped(const juce::StringArray &, int x, int y) override;
    bool isInterestedInDragSource(const SourceDetails &) override;
    void itemDropped(const SourceDetails &) override;

    static constexpr int kPanelWidth = 156, kToolsWidth = 196, kTitleHeight = 17, kHeaderHeight = 17;
    // The panels' whole width: the Main panel, and for a MIDI clip the Pitch and Time panel.
    int panelWidth() const noexcept {
        return panelsFolded_ ? kFoldedWidth : !midi() ? kPanelWidth : panelsVertical() ? kToolsWidth : kPanelWidth + kToolsWidth;
    }
    // How the panels are arranged (manual 8.1.2): side by side, the Main panel and then the tools;
    // stacked in one column, the Main panel above the tools; or by the Clip View's height, stacked
    // once it is high enough to hold both. Chosen from the View menu, from the title's menu
    // (Automatically), or by a pull on the panels' right edge: to the left stacks them, to the
    // right stands them side by side. Kept with the window. An audio clip has the one panel.
    // Stacked until changed, so the Note Editor has the width (the director's Mac test of 4
    // December; Live 11 stacks its Clip, Notes and Envelopes panels in one left column); a column
    // higher than the view scrolls.
    enum class Panels { Automatic, Horizontal, Vertical };
    static constexpr int kMainHeight = 132, kToolsHeight = 264, kStackedHeight = kTitleHeight + kMainHeight + 1 + kToolsHeight;
    static constexpr int kEdgePull = 24;
    Panels arrangement() const noexcept { return arrangement_; }
    void arrange(Panels);
    int programHeight() const noexcept { return midi() && details_->midiProgram ? 37 : 0; }
    bool panelsVertical() const noexcept {
        return midi() && !panelsFolded_ &&
               (arrangement_ == Panels::Vertical || (arrangement_ == Panels::Automatic && getHeight() >= kStackedHeight + programHeight()));
    }
    juce::Rectangle<int> panelsEdge() const noexcept;
    void mouseMove(const juce::MouseEvent &) override;
    // A stacked column higher than the Clip View scrolls under the clip's title, which stays: by
    // the wheel over it, by the thumb at its right (a click above or below the thumb turns a
    // page), and by itself to a field that opens for typing. The place is the view's, not the
    // project's: it is not kept.
    juce::Rectangle<int> columnArea() const noexcept; // what shows of the column, under the title
    int columnHeight() const noexcept;                // the title, the Main panel and the shown tab's tools
    int columnScrollLimit() const noexcept;
    int columnScroll() const noexcept { return std::min(scroll_, columnScrollLimit()); }
    bool scrollColumn(int to);
    juce::Rectangle<int> scrollThumb() const noexcept;
    void mouseWheelMove(const juce::MouseEvent &, const juce::MouseWheelDetails &) override;
    // A double-click on the title folds the panels (manual 8.1.1): the Main panel and the tools
    // give their place to the editor, and a narrow strip in the clip's colour stays, with the
    // activator; a double-click on the strip brings them back. Kept with the window.
    static constexpr int kFoldedWidth = 20;
    bool panelsFolded() const noexcept { return panelsFolded_; }
    void foldPanels(bool fold);
    void mouseDoubleClick(const juce::MouseEvent &) override;
    // The Pitch and Time panel (manual 8.5), for a MIDI clip: the notes' range, Transpose, and the
    // utilities. Each acts on the selected notes, or on all of them when none is selected, and is
    // one undo step.
    // After Live's, ADI's additions from Cubase's Key Editor (ADR-0241 d2): Fixed Lengths, Delete
    // Overlaps on one key or on all, and chord editing: a chord of the chosen type on each selected
    // note, inversions and drop voicings of the selected chords.
    enum class Tool {
        FitToScale, Invert, Reverse, Double, Halve, Legato,
        FixedLength, OverlapsMono, OverlapsPoly, Chord, InvertUp, InvertDown, Drop2, Drop3,
        VelocityAdd, VelocityScale, VelocityLimit, DeleteDoubles, RestrictPolyphony, Quantize, AddInterval
    };
    static constexpr Tool kTools[] = {Tool::FitToScale, Tool::Invert,       Tool::Reverse,      Tool::Double,     Tool::Halve,
                                      Tool::Legato,     Tool::FixedLength,  Tool::OverlapsMono, Tool::OverlapsPoly, Tool::Chord,
                                      Tool::InvertUp,   Tool::InvertDown,   Tool::Drop2,        Tool::Drop3,
                                      Tool::VelocityAdd, Tool::VelocityScale, Tool::VelocityLimit, Tool::DeleteDoubles,
                                      Tool::RestrictPolyphony, Tool::Quantize, Tool::AddInterval};
    // The tools panel's first three tabs. Pitch and Time is Live's panel (manual 10.5.9): the range,
    // Transpose, Fit to Scale, Invert, Reverse, the Interval size with Add Interval, the Stretch
    // control with x2 and /2, the Duration chooser with Set Length, and Legato. Functions and
    // Chords hold ADI's additions: the velocity and note functions with the Quantize settings, and
    // the chord and overlap tools.
    static constexpr int kToolTabs = 5, kToolRow = 20;
    juce::Rectangle<int> midiToolBox() const noexcept;
    MidiToolPanel* midiTools() const noexcept { return midiTools_.get(); }
    bool hasToolPreview() const noexcept;
    bool hasMarkerDrag() const noexcept { return notes.hasRulerDrag() || sample.hasMarkerDrag(); }
    bool cancelMarkerDrag() {
        const bool cancelledNotes = notes.cancelRulerDrag();
        const bool cancelledSample = sample.cancelMarkerDrag();
        return cancelledNotes || cancelledSample;
    }
    void cancelTool();
    void cancelDrags();
    bool finishTool();
    // Add Interval: the size, in semitones, or in the scale's degrees while the clip's Scale Mode is on.
    int intervalSize = 7;
    // The Stretch control (manual 10.5.9.5): a factor in per cent, typed or dragged; it stretches the
    // selected notes, or all, from the first one's start, and reads 100 again.
    bool stretch(int percent);
    // The Duration chooser beside Set Length (manual 10.5.9.6): the editing grid's step, or a fixed length.
    struct Duration {
        const char *name;
        std::int64_t ticks; // 0: the editing grid's step
    };
    // Time Range is Fit to Time Range (manual 10.5.5), applied by Set Length as the others are.
    static constexpr std::array<Duration, 8> kDurations = {{{"Time Range", -1},
                                                           {"Grid", 0},
                                                           {"1/32", textproj::kPPQ / 8},
                                                           {"1/16", textproj::kPPQ / 4},
                                                           {"1/8", textproj::kPPQ / 2},
                                                           {"1/4", textproj::kPPQ},
                                                           {"1/2", 2 * textproj::kPPQ},
                                                           {"1 Bar", textproj::kWhole}}};
    std::size_t duration() const noexcept { return duration_; }
    juce::PopupMenu durationMenu() const;
    bool chooseDuration(int item);
    std::int64_t durationTicks() const noexcept;
    juce::Rectangle<int> durationBox() const noexcept;
    // The Functions tab shares the Quantize dialog's settings (manual 10.5.11).
    // Ctrl/Cmd+U and the Quantize button use them. The value is the editing grid or a
    // fixed one; Start and End say which ends move; the amount is how far towards the grid. Swing
    // is ADI's addition (ADR-0242 d1, from Cubase's quantize panel; the engine's op carries it).
    struct QuantizeValue {
        const char *name;
        std::int64_t ticks; // 0: the editing grid
        std::int64_t alternateTicks;
    };
    static constexpr std::array<QuantizeValue, 10> kQuantizeValues = {{{"Current Grid", 0, 0},
                                                                     {"1/4", textproj::kPPQ, 0},
                                                                     {"1/8", textproj::kPPQ / 2, 0},
                                                                     {"1/8T", textproj::kPPQ / 3, 0},
                                                                     {"1/16", textproj::kPPQ / 4, 0},
                                                                     {"1/16T", textproj::kPPQ / 6, 0},
                                                                     {"1/32", textproj::kPPQ / 8, 0},
                                                                     {"1/32T", textproj::kPPQ / 12, 0},
                                                                     {"1/8 + 1/8T", textproj::kPPQ / 2, textproj::kPPQ / 3},
                                                                     {"1/16 + 1/16T", textproj::kPPQ / 4, textproj::kPPQ / 6}}};
    std::size_t quantizeValue() const noexcept { return quantizeValue_; }
    juce::PopupMenu quantizeMenu() const;
    bool chooseQuantize(int item);
    std::int64_t quantizeGrid(bool arrangementGrid = false) const noexcept;
    QuantizeSettings quantizeSettings() const noexcept;
    bool showQuantizeSettings(std::function<bool(QuantizeSettings)> apply = {});
    std::function<void(std::unique_ptr<juce::Component>)> onQuantizeSettings;
    juce::Rectangle<int> quantizeChooserBox() const noexcept;
    juce::Rectangle<int> quantizeStartBox() const noexcept;
    juce::Rectangle<int> quantizeEndBox() const noexcept;
    int quantizeAmount = 100, quantizeSwing = 0;
    bool quantizeStarts = true, quantizeEnds = false;
    // The tools panel has two tabs: Live's Pitch and Time, with the chord tools, and Functions, ADI's
    // additions from Cubase's MIDI functions (ADR-0242 d1): velocities added to, compressed or
    // expanded, and limited; Delete Doubles; Restrict Polyphony. Their amounts are fields on the tab.
    int toolsTab() const noexcept { return toolsTab_; }
    void setToolsTab(int tab);
    juce::Rectangle<int> tabBox(int tab) const noexcept;
    static int tabOf(Tool) noexcept;
    int velocityAmount = 10, velocityPercent = 50, velocityLow = 1, velocityHigh = 127, voices = 4;
    // The chord type Insert Chord uses, chosen from its field's menu; items from 1.
    juce::Rectangle<int> chordBox() const noexcept;
    const ChordType &chordType() const noexcept { return kChordTypes[chord_]; }
    juce::PopupMenu chordMenu() const;
    bool chooseChord(int item);
    juce::Rectangle<int> toolsArea() const noexcept;
    juce::Rectangle<int> rangeBox() const noexcept;
    juce::Rectangle<int> toolBox(Tool) const noexcept;
    static const char *toolName(Tool) noexcept;
    bool runTool(Tool);
    bool transpose(int semitones);
    // The scale row has independent root and scale-name choosers (manual 8.2.5).
    juce::PopupMenu scaleMenu(bool roots) const;
    bool chooseScale(bool roots, int item);
    // Extended Clip Properties, Live 12 section 8.3.2. Zero is unset.
    juce::Rectangle<int> programBox(int index) const noexcept;
    bool chooseProgram(int index, int value);
    int programValue(int index) const noexcept; // -1 for mixed values
    std::function<void(bool roots, const juce::PopupMenu &)> onScaleMenu;
    // The Main panel's fields (manual 8.2). A drag on one changes it by bars, beats or sixteenths,
    // as the part of the field grabbed; a single click opens it for typing after the double-click
    // interval; Start, End, Position and
    // Length have Live's Set button, which takes the arrangement's insert marker. Each change is
    // one of the clip's own ops (N33), one undo step.
    enum class Field {
        None, Start, End, Position, Length, Signature, Transpose,
        VelocityAmount, VelocityPercent, VelocityLow, VelocityHigh, Voices,
        RandomAmount, RampStart, RampEnd, Deviation, ChanceAmount, FilterA, FilterB, FilterC, QuantizeAmount, QuantizeSwing, Interval, Stretch, Name, Gain,
        SourceTempo, WarpValue, WarpFlux, Pitch, Detune
    };
    // The title bar's context menu (manual 8.1.1): Rename, which opens the name for typing, and the
    // colour, one of the palette's fourteen. With several clips shown both act on all of them
    // (manual 10.8); one undo step. Item 1 is Rename; items 100 on are the colours.
    static constexpr int kTitleColours = 14;
    static constexpr int kSaveSampleDefaults = 4;
    juce::PopupMenu titleMenu() const;
    bool chooseTitleItem(int item);
    bool rename(const juce::String &name);
    bool recolour(int colour);
    // Find and Select Notes (manual 10.5.3). The header's Find switch (Ctrl/Cmd+Shift+F in the
    // editor) shows a bar of note filters under the header: a chooser of the eight filters, the
    // chosen filter's controls, Invert and Select. A control changed applies the filter and selects
    // what every applied filter finds; an applied filter has a dot in the chooser; a plain click in
    // the editor lets all of them go. The number fields are the chosen filter's: Time counts whole
    // beats from the clip's Start (start, length, repeat), Duration counts sixteenths.
    // The editor's settings that are kept with the window (the grid, Highlight Scale, the notes'
    // colours, the Quantize settings): taken from the window's state as it opens, and written back
    // whenever one of them changes.
    void applyState(const WindowState &);
    // The Status Bar's Clip View Selector (manual 8.7): a drag in it scrolls the shown editor by
    // that share of the clip's length, and zooms it by the pixels moved up or down; and the time
    // the editor shows, in the song's ticks, for the selector's frame.
    void selectorDrag(double clipShare, int downBy);
    std::pair<std::int64_t, std::int64_t> shownSpan() const noexcept;
    void keepSettings();
    bool filtersShown() const noexcept { return filtersShown_; }
    void showFilters(bool);
    void clearFilters();
    NoteFilter filter() const noexcept { return filter_; }
    juce::PopupMenu filterMenu() const;
    bool chooseFilter(int item);
    bool applyFilter();
    bool toggleFilterInvert();
    // The chosen filter's switches: Pitch has twelve, Condition three, Count and Scale one each.
    int filterToggleCount() const noexcept;
    bool filterToggle(int index) const noexcept;
    bool clickFilterToggle(int index);
    juce::Rectangle<int> filterArea() const noexcept;
    juce::Rectangle<int> findBox() const noexcept;
    // The header's chooser of what the notes are coloured by.
    juce::Rectangle<int> coloursBox() const noexcept;
    // The editing grid's chooser, on the header's grid readout (manual 10.2.1): the adaptive
    // widths, the fixed ones, triplets and snapping. Items 1 to 5 are the adaptive widths, widest
    // first; 10 on, the fixed ones from 8 Bars to 1/32; 30 Triplet Grid; 31 Snap to Grid.
    juce::Rectangle<int> gridBox() const noexcept;
    juce::PopupMenu gridMenu(int idOffset = 0) const;
    bool chooseGrid(int item);
    juce::PopupMenu coloursMenu() const;
    bool chooseColours(int item);
    juce::Rectangle<int> filterChooserBox() const noexcept;
    juce::Rectangle<int> filterToggleBox(int index) const noexcept;
    juce::Rectangle<int> filterInvertBox() const noexcept;
    juce::Rectangle<int> filterSelectBox() const noexcept;
    NoteFilters filters;
    int filterTimeStart = 0, filterTimeLength = 1, filterTimeRepeat = 0, filterDurationMin = 1, filterDurationMax = 4;
    // Live's Velocity Controls (manual 10.5.12), in a strip under the editor's lanes: Randomize
    // with its amount, and the Ramp's start and end values. Randomize raises or lowers each
    // selected note's velocity (every note's when none is selected) by up to the amount; typing
    // the amount and Enter randomizes too. A Ramp value set, typed or dragged, spreads the notes'
    // velocities evenly from the start value at the first note to the end value at the last.
    static constexpr int kStripHeight = 18;
    juce::Rectangle<int> velocityStripArea() const noexcept;
    juce::Rectangle<int> randomizeBox() const noexcept;
    juce::Rectangle<int> laneSelectorBox() const noexcept;
    juce::Rectangle<int> chanceControl(int item) const noexcept;
    bool randomizeChance();
    int chanceAmount = 20, deviation = 0;
    bool randomize();
    bool ramp();
    int randomAmount = 20, rampStart = 100, rampEnd = 100;
    // One random value from -amount to +amount; a test puts its own in.
    std::function<int(int)> randomOffset;
    juce::Rectangle<int> fieldBox(Field) const noexcept;
    juce::Rectangle<int> setBox(Field) const noexcept;
    juce::Rectangle<int> loopBox() const noexcept;
    juce::Rectangle<int> warpBox() const noexcept;
    juce::Rectangle<int> warpModeBox() const noexcept;
    juce::Rectangle<int> ramBox() const noexcept;
    juce::Rectangle<int> beatsBox(bool loop) const noexcept;
    juce::PopupMenu beatsMenu(bool loop) const;
    bool chooseBeats(bool loop, int item);
    juce::PopupMenu warpModeMenu() const;
    bool chooseWarpMode(int item);
    juce::Rectangle<int> sourceTempoFactorBox(bool doubleTempo) const noexcept;
    Field fieldAt(juce::Point<int>) const noexcept;
    // A value typed into a field: a position as 1.1.1, a length as 2.0.0, a signature as 3/4.
    bool typeField(Field, const juce::String &);
    // A field set to a time, in the clip's own ticks.
    bool setField(Field, std::int64_t ticks);
    // The field's Set button.
    bool setFieldHere(Field);
    bool toggleLoop();
    bool toggleWarp();
    // The field open for typing, and its editor.
    Field editing() const noexcept { return editing_; }
    juce::TextEditor &fieldEditor() noexcept { return editor_; }
    // The clip shown: 0 for none. It stays while nothing else is selected, as Live's does.
    std::int64_t clip() const noexcept { return clip_; }
    const engine::ClipDetails *details() const noexcept;
    // Why the clip, or its notes, cannot be shown; empty when they can.
    const std::string &problem() const noexcept { return problem_; }
    bool midi() const noexcept { return details_ && !mixed_ && details_->kind == "midi"; }
    bool audio() const noexcept { return details_ && !mixed_ && details_->kind == "audio"; }
    // Multi-clip editing (manual 10.8): the other selected MIDI clips, up to eight in all, drawn in
    // the same editor, each in its own colour. Editing applies to the clip being edited; `activate`
    // makes another of them that clip. Focus (N, and the header's switch) greys the others.
    static constexpr std::size_t kMaxClips = 8;
    const std::vector<ClipLayer> &others() const noexcept { return others_; }
    bool activate(std::int64_t clip);
    bool focus() const noexcept { return focus_; }
    void setFocus(bool);
    juce::Rectangle<int> focusBox() const noexcept;
    // The header's Scale switch (Fold to Scale, G) and Highlight switch (Highlight Scale, K).
    juce::Rectangle<int> scaleFoldBox() const noexcept;
    juce::Rectangle<int> highlightBox() const noexcept;
    juce::Rectangle<int> scaleModeBox() const noexcept;
    juce::Rectangle<int> scaleRootBox() const noexcept;
    juce::Rectangle<int> scaleNameBox() const noexcept;
    bool toggleScaleMode();
    // The clip in the frame's snapshot: its audio source and its track.
    const engine::ClipNode *node() const noexcept { return node_; }
    juce::Colour colour() const noexcept { return colour_; }
    const textproj::Meter &meter() const noexcept { return meter_; }
    std::int64_t beatOrigin() const noexcept { return details_ ? details_->beatOriginTicks.value_or(0) : 0; }
    juce::Rectangle<int> activatorArea() const noexcept;
    juce::Rectangle<int> titleArea() const noexcept;
    juce::Rectangle<int> mainArea() const noexcept;
    juce::Rectangle<int> headerArea() const noexcept;
    juce::Rectangle<int> sampleNameBox() const noexcept;
    juce::Rectangle<int> sampleEditBox() const noexcept;
    // The Note Editor's Fold switch, in the header (manual 10.2).
    juce::Rectangle<int> foldBox() const noexcept;
    // Its Draw Mode switch beside it (manual 10.4.1).
    juce::Rectangle<int> drawBox() const noexcept;
    // The trim tool's switch (ADR-0241 d2).
    juce::Rectangle<int> trimBox() const noexcept;
    juce::Rectangle<int> editorArea() const noexcept;
    // The Main panel's readings, as drawn (manual 8.2): Start, End, Position, Length, Signature.
    struct Readings {
        juce::String start, end, position, length, signature, scaleRoot, scaleName, grid, transpose, range, title;
        juce::String sampleName, sampleProperties;
        bool loop = false;
        bool loopMixed = false;
        bool warpMixed = false;
        bool ramMixed = false;
        bool activatorMixed = false;
        bool scaleModeMixed = false;
    };
    Readings readings() const;
    // Reads the clip again now: after an edit of this view's, before the next frame.
    void reread();
    // The notes last cut or copied in this window's Clip View, each with its start counted from the
    // first of them; they stay while other clips are opened.
    std::vector<engine::ClipNote> noteClipboard;
    // Where each of them came from, and which clips were shown, and which was being edited, when
    // they were copied: while that is unchanged, Paste puts each note back into its own clip
    // (manual 10.8); after another clip is chosen, all go into the edited one.
    std::vector<std::int64_t> noteClipboardClips, noteClipboardShown;
    std::int64_t noteClipboardEdited = 0;
    std::uint64_t noteClipboardGeneration = 0;
    // The shown clips' ids, the edited one first.
    std::vector<std::int64_t> shownClips() const;
    // Every place this panel and its editor draw text, in the panel's coordinates.
    std::vector<juce::Rectangle<int>> textAreas() const;

    AdiRootComponent &root;
    NoteEditor notes;
    SampleEditor sample;
    ClipControllerEditor envelopes;
    AudioEnvelopeEditor audioEnvelopes;
    bool audioLanes() const noexcept { return audio() && details_->modulation && others_.empty(); }
    void showEnvelopes(bool);
    bool envelopesShown() const noexcept { return (midi() || audioLanes()) && envelopesShown_; }
    juce::Button &envelopesTab() noexcept { return envelopesTab_; }
    juce::ComboBox &grooveChooser() noexcept { return grooveChooser_; }
    bool pickGroove(std::int64_t target, std::int64_t key, const juce::String &file = {});
    void visibilityChanged() override;

  private:
    void read(const SnapshotReader &);
    friend class NoteEditor;
    friend class SampleEditor;
    void fitArrangementSelection(const SnapshotReader &);
    bool commit(TrackEdit);
    bool loopAvailable() const noexcept;
    bool fieldEnabled(Field) const noexcept;
    bool unwarpedTimeField(Field) const noexcept;
    std::int64_t fieldMilliseconds(Field) const noexcept;
    std::int64_t adjustedMilliseconds(Field, int part, int steps) const noexcept;
    static constexpr int kScaleHeaderGap = 4;
    int highlightWidth() const noexcept;
    juce::Rectangle<int> scaleFoldSlot() const noexcept;
    juce::Rectangle<int> sampleMetadataArea() const noexcept;
    int sampleToolsRight() const noexcept;
    struct WarpControl {
        const char *key, *label;
        double value, low, high, initial;
        bool wholeSteps = false;
    };
    std::optional<WarpControl> warpControl(Field) const noexcept;
    bool commitWarpValue(const char *key, double value);
    void editSample();
    bool setGain(double db, bool relative = false);
    int pitchPart(Field, bool preview = false) const noexcept;
    bool setPitch(Field, int, bool relative, bool absoluteCents = false);
    void previewFieldDrag(double amount);
    bool setWarp(bool enabled, std::optional<double> sourceBpm = {},
                 std::optional<audio::WarpMode> requestedMode = {});
    double draggedGain() const noexcept;
    std::int64_t fieldTicks(Field) const noexcept;
    std::int64_t adjustedTicks(Field, int part, int steps) const noexcept;
    std::pair<std::int64_t, std::int64_t> adjustedSignature(int part, int steps) const noexcept;
    void adjustField(Field, int part, double steps);
    bool resetField(Field);
    juce::String fieldText(Field);
    void openEditor(Field, int part = 0, juce::juce_wchar first = 0);
    void showTitleMenu(const juce::PopupMenu::Options &);
    void closeEditor();
    bool stepEditedField(const juce::KeyPress &);
    juce::Rectangle<int> scaleRow() const noexcept;
    int fieldPart(Field, int x) const noexcept;
    void layoutValueFields();
    void cancelFieldDrag();
    class FieldSlider;
    std::array<std::unique_ptr<FieldSlider>, static_cast<std::size_t>(Field::Detune) + 1> valueFields_;
    void showScaleMenu(bool roots);
    // A field of the Functions tab: the number it holds and its range; null for any other field.
    int *plainField(Field, int *low = nullptr, int *high = nullptr) noexcept;
    // What follows a number field's change: a Ramp value ramps; the Randomize amount typed randomizes.
    void numberChanged(Field, bool typed);
    juce::TextButton envelopesTab_{"Envelopes"};
    juce::ComboBox grooveChooser_;
    juce::TextButton grooveSwap_{"Swap"}, grooveCommit_{"Commit"};
    std::vector<std::int64_t> grooveIds_;
    void refreshGrooveChooser();
    bool envelopesShown_ = false;
    bool panelsFolded_ = false;
    Panels arrangement_ = Panels::Vertical;
    bool edgeDrag_ = false, wasVertical_ = false;
    int edgeFrom_ = 0;
    int scroll_ = 0, thumbFrom_ = 0, thumbScroll_ = 0, thumbLastY_ = 0;
    bool thumbDrag_ = false;
    // An edit of the Main panel's that belongs to every shown clip (manual 10.8: loop, signature and
    // scale apply to all the selected clips): `build` makes it for one clip; one batch, one undo
    // step. The edited clip's refusal refuses it; another clip that cannot take it is passed over.
    bool commitForAll(const std::function<TrackEdit(const engine::ClipDetails &)> &build);
    bool editTimeField(Field, std::optional<std::int64_t> value);
    const engine::ClipNode *nodeForEdit(const engine::ClipDetails &) const;
    bool filtersShown_ = false;
    NoteFilter filter_ = NoteFilter::Pitch;
    // How many number fields the chosen filter has, and their names.
    int filterFieldCount() const noexcept;
    const char *filterFieldName(int slot) const noexcept;
    const char *filterToggleName(int index) const noexcept;
    std::mt19937 random_{std::random_device{}()};
    std::int64_t clip_ = 0, wanted_ = 0;
    struct ArrangementRange {
        std::int64_t clip, from, to;
        std::pair<std::int64_t, std::int64_t> source;
        bool operator==(const ArrangementRange &) const = default;
    };
    std::optional<ArrangementRange> fittedRange_;
    std::vector<std::int64_t> shown_;
    std::vector<ClipLayer> others_;
    bool mixed_ = false;
    bool focus_ = false;
    std::uint64_t generation_ = 0, statusStamp_ = 0;
    bool read_ = false;
    std::optional<engine::ClipDetails> details_;
    juce::String gainText_, draggedGainText_;
    std::string problem_;
    const engine::ClipNode *node_ = nullptr;
    // The edited clip's track's name, from this frame's snapshot: what an unnamed clip's title reads.
    std::string trackName_; // as the header shows it, so owned; made again only when its source changes
    std::string trackStored_; // the stored name and the number `trackName_` was made from
    std::size_t trackNumber_ = 0;
    bool trackNamed_ = false;
    juce::Colour colour_;
    textproj::Meter meter_;
    std::vector<textproj::Meter> clipMeters_;
    mutable std::vector<juce::Rectangle<int>> labels_;
    Field pressed_ = Field::None, editing_ = Field::None;
    bool dragged_ = false;
    int pressPart_ = 0, dragSteps_ = 0, editPart_ = 0;
    double dragAmount_ = 0.;
    std::optional<double> sharedDragValue_; // dB or cents after touching a limit
    std::size_t chord_ = 0, quantizeValue_ = 0, duration_ = 1; // Grid
    int toolsTab_ = 0;
    std::unique_ptr<MidiToolPanel> midiTools_;
    std::unique_ptr<juce::Viewport> toolViewport_;
    juce::String editorReading_;
    std::uint64_t editorGeneration_ = 0;
    juce::Component::SafePointer<juce::DialogWindow> quantizeDialog_;
    class FieldEditor final : public juce::TextEditor {
      public:
        explicit FieldEditor(ClipViewPanel &owner) : owner_(owner) {}
        bool keyPressed(const juce::KeyPress &key) override;

      private:
        ClipViewPanel &owner_;
    } editor_{*this};
};

// The Clip View's top edge: dragging it grows the view, and dragging it to the very bottom of the
// window closes it when the mouse is let go (manual 8), its height kept for when it opens again.
// A double-click on it closes the detail views, and with both closed it stays at the Arrangement's
// foot, where a double-click opens them again as they were (the director's Mac test of 4 December).
class ClipViewResizer final : public juce::Component {
  public:
    explicit ClipViewResizer(AdiRootComponent &);
    void mouseDown(const juce::MouseEvent &) override;
    void mouseDrag(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    void mouseDoubleClick(const juce::MouseEvent &) override;
    // How near the Status Bar the mouse must come for a drag to close the view: the window's foot.
    static constexpr int kCloseReach = 24;

  private:
    AdiRootComponent &root;
    int start = 0, stored = 0, lastDelta = 0;
    // held: a left press on the open view's edge; moved: past the shared slop (movedPastSlop).
    bool closing = false, held = false, moved = false;
};
} // namespace adi::ui
