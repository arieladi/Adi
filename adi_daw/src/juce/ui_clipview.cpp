// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_clipview.hpp"
#include "adi/groove.hpp"
#include "ui_midi_tools.hpp"
#include "adi/ui/time_ruler.hpp"
#include "adi/edit_plan.hpp"
#include "adi/warp_commands.hpp"
#include "ui_controls.hpp"
#include "ui_computer_midi_keys.hpp"
#include "ui_decimal.hpp"
#include "ui_groove_file.hpp"
#include "ui_shell.hpp"
#include "ui_time_navigation.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/ui/import_choices.hpp"
#include "adi/ui/library_listing.hpp"
#include "adi/ui/loop_edits.hpp"
#include "adi/ui/meters.hpp"
#include "adi/ui/waveform.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <map>
#include <unordered_set>
#include <numeric>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
namespace adi::ui {
namespace {
// The playback reader accepts clip gain within this finite dB range.
constexpr double kClipGainLimitDb = 120.;
constexpr int kPitchLimitCents = 4800;
constexpr int kLoopWidth = 42, kScaleModeWidth = 38, kScaleRootWidth = 53, kScaleControlGap = 4;
constexpr std::array kProgramFields{&MidiProgram::bank, &MidiProgram::subBank, &MidiProgram::program};
juce::String programText(int value) {
    return value == 0 ? juce::String::charToString(0x2014) : juce::String(value);
}
const char *scaleRootName(int key) {
    return kScaleRoots[static_cast<std::size_t>((key % 12 + 12) % 12)];
}
const juce::String kGainLabel{"Gain"};
juce::String clipGainText(double db) { return juce::String(db, 2) + " dB"; }
const juce::String kUnsetWarpModeLabel{"Warp Mode"};
const auto kWarpModeLabels = [] {
    std::array<juce::String, kWarpModeChoices.size()> labels;
    for (std::size_t i = 0; i < labels.size(); ++i)
        labels[i] = kWarpModeChoices[i].name;
    return labels;
}();

// Pending the direct Live reading (R20): an editor click places its local cursor.
constexpr bool kNoteEditorClickMovesArrangementInsertMarker = false;

// SC-210. The grid works in nonnegative ticks. Put enough whole bars before
// 1.1.1 for the pickup, in multiples of 16 so even the 8-bar triplet grid
// lands on 1.1.1. Only the ruler, snapping and position fields use this offset.
struct BeatGrid {
    std::int64_t bars = 0, padding = 0;
    BeatGrid(std::int64_t origin, const textproj::Meter &meter) {
        const auto span = meter.barTicks();
        if (origin > 0 && span > 0) {
            bars = ((origin - 1) / (16 * span) + 1) * 16;
            padding = bars * span - origin;
        }
    }
};
// Live's position fields read bar. beat. sixteenth from 1 (manual 8.2).
juce::String positionText(std::int64_t tick, const std::vector<textproj::Meter> &meters, std::int64_t origin) {
    const BeatGrid grid(origin, meters.front());
    const bool before = tick < 0 && origin == 0;
    auto at = barPosition(before ? -tick : tick + grid.padding, meters);
    at.bar -= grid.bars;
    return (before ? juce::String("-") : juce::String()) + juce::String(at.bar) + ". " + juce::String(at.beat) + ". " +
           juce::String(at.sixteenth);
}
juce::String lengthText(std::int64_t ticks, const textproj::Meter &meter) {
    const auto l = barsBeats(ticks, meter);
    return juce::String(l.bars) + ". " + juce::String(l.beats) + ". " + juce::String(l.sixteenths);
}
juce::String sourceClockText(std::int64_t milliseconds) {
    const auto total = std::max<std::int64_t>(0, milliseconds);
    return juce::String(static_cast<juce::int64>(total / 60000)) + ":" +
           juce::String(static_cast<int>((total / 1000) % 60)).paddedLeft('0', 2) + "." +
           juce::String(static_cast<int>(total % 1000)).paddedLeft('0', 3);
}
std::optional<std::int64_t> parseSourceClock(const juce::String &text) {
    const std::string_view clock(text.toRawUTF8());
    const auto colon = clock.find(':');
    if (colon == clock.npos || colon == 0)
        return std::nullopt;
    const auto dot = clock.find('.', colon + 1), comma = clock.find(',', colon + 1);
    if ((dot != clock.npos) == (comma != clock.npos))
        return std::nullopt;
    const auto point = dot != clock.npos ? dot : comma;
    if (point <= colon + 1 || point + 1 >= clock.size())
        return std::nullopt;
    const auto fraction = clock.substr(point + 1);
    if (fraction.size() > 3)
        return std::nullopt;
    const auto read = [](std::string_view part, std::int64_t &value) {
        const auto *end = part.data() + part.size();
        const auto result = std::from_chars(part.data(), end, value);
        return result.ec == std::errc{} && result.ptr == end && value >= 0 && part.front() != '-';
    };
    std::int64_t minutes = 0, seconds = 0, milliseconds = 0;
    constexpr auto maxSourceMs = std::numeric_limits<std::int64_t>::max() / 1000000;
    if (!read(clock.substr(0, colon), minutes) || minutes >= maxSourceMs / 60000 ||
        !read(clock.substr(colon + 1, point - colon - 1), seconds) || seconds >= 60 || !read(fraction, milliseconds))
        return std::nullopt;
    for (auto digits = fraction.size(); digits < 3; ++digits)
        milliseconds *= 10;
    return minutes * 60000 + seconds * 1000 + milliseconds;
}
// The time ruler both editors share: the song's bars along the foot of a dark band, as the
// arrangement's beat-time ruler draws them. The Note Editor also marks the finer editing grid.
void paintRuler(juce::Graphics &g, juce::Rectangle<int> area, const ArrangementGeometry &time,
                const std::vector<textproj::Meter> &meters, std::int64_t pickupBars = 0) {
    g.setColour(look::band);
    g.fillRect(area);
    juce::Graphics::ScopedSaveState state(g);
    g.reduceClipRegion(area);
    const auto from = time.tick(0.), to = time.tick(static_cast<double>(area.getWidth()));
    const auto &first = meterAt(from, meters);
    const double beatPx = 4. / std::max<double>(1, first.denominator) * time.scale;
    constexpr auto labelSpacing = ArrangementGeometry::kClipRulerLabelSpacing;
    std::int64_t beatStep = 1;
    while (beatStep < first.numerator && static_cast<double>(beatStep) * beatPx < labelSpacing)
        beatStep *= 2;
    const bool beats = beatStep < first.numerator;
    std::int64_t barStep = 1;
    while (static_cast<double>(barStep) * beatPx * first.numerator < labelSpacing)
        barStep *= 2;
    const int foot = area.getBottom();
    g.setFont(look::font(look::fontLabel, true));
    auto label = [&](std::int64_t tick, const juce::String &text) {
        const int x = area.getX() + static_cast<int>(time.drawableX(tick));
        g.setColour(look::rulerLabel);
        g.fillRect(x, foot - 9, 1, 7);
        g.setColour(look::textOnBand);
        g.drawText(text, x + 4, foot - 14, 60, 13, juce::Justification::centredLeft);
    };
    const auto minTick = time.minLeftTick();
    const auto minBar = minTick < 0 ? minTick - first.barTicks() : std::int64_t{0};
    forEachBar(from - first.barTicks(), to, meters, [&](std::int64_t tick, std::int64_t bar) {
        bar -= pickupBars;
        if (!beats) {
            if ((bar - 1) % barStep == 0)
                label(tick, juce::String(bar));
            return;
        }
        label(tick, juce::String(bar));
        const auto &m = meterAt(tick, meters);
        const auto beatTicks = textproj::kWhole / std::max<std::int64_t>(1, m.denominator);
        auto until = std::numeric_limits<std::int64_t>::max();
        for (const auto &next : meters)
            if (next.start_ticks > tick) {
                until = next.start_ticks;
                break;
            }
        for (std::int64_t b = beatStep; b < m.numerator && tick + b * beatTicks < until; b += beatStep)
            label(tick + b * beatTicks, juce::String(bar) + "." + juce::String(b + 1));
    }, minBar);
    time.forEachRulerSubdivision(from, to, meters, [&](std::int64_t tick, const std::optional<BarPosition> &at) {
        if (at) {
            label(tick, juce::String(at->bar - pickupBars) + "." + juce::String(at->beat) + "." + juce::String(at->sixteenth));
        } else {
            g.setColour(look::rulerLabel);
            g.fillRect(area.getX() + static_cast<int>(time.drawableX(tick)), foot - 5, 1, 3);
        }
    });
}
// The editing grid's lines and the bar lines over them, across `area`.
void paintGrid(juce::Graphics &g, juce::Rectangle<int> area, const ArrangementGeometry &time,
               const std::vector<textproj::Meter> &meters) {
    const auto from = time.tick(0.), to = time.tick(static_cast<double>(area.getWidth()));
    g.setColour(look::lane.darker(0.2f));
    time.forEachGridLine(from, to, [&](std::int64_t tick) {
        g.fillRect(area.getX() + static_cast<int>(time.drawableX(tick)), area.getY(), 1, area.getHeight());
    });
    g.setColour(look::lane.darker(0.5f));
    forEachBar(from, to, meters, [&](std::int64_t tick, std::int64_t) {
        g.fillRect(area.getX() + static_cast<int>(time.drawableX(tick)), area.getY(), 1, area.getHeight());
    }, time.minLeftTick());
}
// The song-time range a clip's active notes and loop span in the Note Editor.
std::pair<std::int64_t, std::int64_t> visibleClipRange(const engine::ClipDetails &clip) noexcept {
    const auto window = ClipWindow::of(clip);
    auto from = window.pos, to = window.end();
    if (clip.loopEnabled && loopLengthOf(clip) > 0) {
        const auto loopFrom = window.toArrangement(clip.loopStartTicks);
        const auto loopTo = window.toArrangement(clip.loopStartTicks + loopLengthOf(clip));
        from = std::min(from, loopFrom);
        to = std::max(to, loopTo);
    }
    return {from, to};
}
// What lies outside the clip is there, and dimmed.
void shadeOutside(juce::Graphics &g, juce::Rectangle<int> area, const ArrangementGeometry &time,
                  const ClipWindow &window) {
    const int start = area.getX() + static_cast<int>(std::clamp(time.x(window.pos), -1., 1e6));
    const int end = area.getX() + static_cast<int>(std::clamp(time.x(window.end()), -1., 1e6));
    g.setColour(look::ink.withAlpha(0.16f));
    if (start > area.getX())
        g.fillRect(area.getX(), area.getY(), start - area.getX(), area.getHeight());
    if (end < area.getRight())
        g.fillRect(std::max(area.getX(), end), area.getY(), area.getRight() - std::max(area.getX(), end),
                   area.getHeight());
}
// Alt on Windows/Linux or Cmd on macOS bypasses snapping and starts note-velocity drags.
bool alternateNoteGesture(const juce::ModifierKeys &mods) noexcept {
#if JUCE_MAC
    return mods.isCommandDown();
#else
    return mods.isAltDown();
#endif
}
// Shift (or a sideways wheel) scrolls time, as in the Arrangement (manual 10.2).
bool timeWheel(ArrangementGeometry &time, const juce::MouseEvent &e, const juce::MouseWheelDetails &w,
               juce::Rectangle<int> area, bool zoomOnSelection, auto selectionAnchor) {
    if (const auto zoom = wheelTimeZoom(e.mods); zoom != WheelTimeZoom::None) {
        const auto selected = zoom == WheelTimeZoom::Selection && zoomOnSelection ? selectionAnchor() : std::nullopt;
        const double pointer = std::max(0., static_cast<double>(e.position.x) - area.getX());
        zoomTimeWithWheel(time, w, pointer, area.getWidth(), selected);
        return true;
    }
    if (e.mods.isShiftDown() || std::abs(w.deltaX) > std::abs(w.deltaY)) {
        const float delta = e.mods.isShiftDown() ? shiftedWheelDelta(w) : w.deltaX;
        time.pan(static_cast<double>(-delta) * 240.);
        return true;
    }
    return false;
}
bool timeMagnify(ArrangementGeometry &time, float factor, double pixel) {
    if (!std::isfinite(factor) || factor <= 0.f || factor == 1.f)
        return false;
    time.zoom(factor, std::max(0., pixel));
    return true;
}
} // namespace

// ---------------------------------------------------------------------------------------------
NoteEditor::NoteEditor(ClipViewPanel &p) : panel(p) {
    time.clipEditor = true;
    setTitle("MIDI Note Editor");
    setOpaque(true);
    setWantsKeyboardFocus(true);
    addChildComponent(playhead);
    addAndMakeVisible(preview_);
    preview_.setTitle("Preview MIDI Notes");
    preview_.setTooltip("Hear notes when you select, draw or move them, or play the piano ruler.");
    preview_.getProperties().set("live.font", 9.0);
    preview_.setToggleState(true, juce::dontSendNotification);
    preview_.onClick = [this] {
        const bool on = !preview_.getToggleState();
        preview_.setToggleState(on, juce::dontSendNotification);
        if (!on) {
            pianoPreviewHeld_ = false;
            if (panel.root.stopMidiPreview)
                panel.root.stopMidiPreview();
        }
    };
}
void NoteEditor::audition(std::int64_t track, int key, int velocity, bool held) {
    if (!preview_.getToggleState() || !panel.root.previewMidiNote)
        return;
    const bool started = panel.root.previewMidiNote(track, key, velocity, held);
    if (held)
        pianoPreviewHeld_ = started;
}
void NoteEditor::auditionSelected() {
    if (const auto *clip = panel.details(); clip != nullptr && !selected_.empty())
        if (const auto *note = note_edits_detail::find(*clip, selected_.ids().front()))
            audition(clip->trackId, note->key, note->velocity);
}
void NoteEditor::releasePianoPreview() {
    if (std::exchange(pianoPreviewHeld_, false) && panel.root.stopMidiPreview)
        panel.root.stopMidiPreview();
}
void NoteEditor::focusLost(FocusChangeType) { releasePianoPreview(); }
bool NoteEditor::keySounding(int key) const noexcept {
    return key >= 0 && key < kNoteKeys &&
           (soundingKeys_[static_cast<std::size_t>(key / 64)] & (std::uint64_t{1} << (key % 64))) != 0;
}
void NoteEditor::frame() {
    const auto *clip = panel.details();
    if (pianoPreviewHeld_ && (clip == nullptr || clip->kind != "midi" || !panel.root.state().clipView))
        releasePianoPreview();
    const auto sounding = clip != nullptr && clip->kind == "midi" && panel.root.midiKeysSounding
                              ? panel.root.midiKeysSounding(clip->trackId) : std::array<std::uint64_t, 2>{};
    if (sounding != soundingKeys_) {
        soundingKeys_ = sounding;
        repaint(keysArea());
    }
    // Live draws the playhead only while it plays; here over the key tracks and the Velocity lane.
    const auto area = notesArea();
    const auto songTick = panel.root.timelineTick();
    const auto tick = clip != nullptr ? noteEditorPlayheadTick(*clip, songTick) : songTick;
    const bool playing = clip != nullptr && panel.root.playing();
    if (playing && panel.root.state().follow && !panel.root.arrangement.followPaused && area.getWidth() > 0) {
        // Follow (manual 8.7, 10.2.2): a page at a time, as the playhead leaves the editor.
        if (const double at = time.x(tick); at < 0 || at >= area.getWidth()) {
            time.left = std::max(time.minLeft, static_cast<double>(tick) / textproj::kPPQ);
            repaint();
        }
    }
    const int x = static_cast<int>(std::clamp(time.x(tick), -1e7, 1e7));
    playhead.setVisible(playing && x >= 0 && x < area.getWidth());
    playhead.setBounds(area.getX() + x, area.getY(), 1, getHeight() - area.getY());
}
void NoteEditor::setLaneShape(LaneShape shape) {
    shape_ = shape;
    repaint();
}
juce::Rectangle<int> NoteEditor::shapeBox() const noexcept {
    const auto lane = velocityArea();
    return lane.isEmpty() ? juce::Rectangle<int>() : juce::Rectangle<int>(2, lane.getY() + 18, kKeysWidth - 5, 13);
}
juce::PopupMenu NoteEditor::shapeMenu() const {
    juce::PopupMenu menu;
    int id = 1;
    for (const auto *name : kLaneShapeNames) {
        menu.addItem(id, name, true, static_cast<int>(shape_) == id - 1);
        ++id;
    }
    return menu;
}
bool NoteEditor::chooseShape(int item) {
    if (item < 1 || item > static_cast<int>(kLaneShapeNames.size()))
        return false;
    setLaneShape(static_cast<LaneShape>(item - 1));
    return true;
}
void NoteEditor::shapeStroke() {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return;
    const auto lane = velocityArea().withTrimmedTop(1);
    const double top = lane.getY() + 5, height = lane.getHeight() - 10;
    const auto window = ClipWindow::of(*clip);
    const auto xOf = [&](const engine::ClipNote &n) { return lane.getX() + time.x(window.toArrangement(n.startTicks)); };
    if (shape_ == LaneShape::Paint) {
        // Paint: every note the pointer passes takes the value under it, and keeps it.
        const int value = velocityAt(to_.y, top, height);
        for (const auto &n : clip->notes) {
            if (std::abs(xOf(n) - to_.x) > 4)
                continue;
            const auto had = std::find_if(shapePreview_.begin(), shapePreview_.end(),
                                          [&](const auto &v) { return v.first == n.id; });
            if (had != shapePreview_.end())
                had->second = value;
            else
                shapePreview_.emplace_back(n.id, value);
        }
        return;
    }
    // The others: every note between the stroke's ends takes the shape's value at its place.
    shapePreview_.clear();
    const double first = velocityAt(from_.y, top, height), last = velocityAt(to_.y, top, height);
    const double x0 = from_.x, x1 = to_.x;
    const double cycles = std::abs(x1 - x0) / time.scale * static_cast<double>(textproj::kPPQ) /
                          (4. * static_cast<double>(gridTicks()));
    for (const auto &n : clip->notes) {
        const double x = xOf(n);
        if (x < std::min(x0, x1) - .5 || x > std::max(x0, x1) + .5)
            continue;
        const double t = x1 == x0 ? 1. : (x - x0) / (x1 - x0);
        shapePreview_.emplace_back(
            n.id, std::clamp(static_cast<int>(std::lround(shapeValue(shape_, t, first, last, cycles))), 1, 127));
    }
}
void NoteEditor::setTrimMode(bool on) {
    trimMode_ = on;
    if (on && drawMode_) {
        setDrawMode(false);
        return;
    }
    updateCursor();
    panel.repaint();
}
void NoteEditor::trimStroke(const juce::ModifierKeys &mods) {
    trimPreview_.clear();
    const auto *clip = panel.details();
    if (clip == nullptr)
        return;
    // Each note the stroke crosses (its key track between the stroke's ends, the stroke inside its
    // length) ends where the stroke is, on the grid unless snapping is bypassed.
    const auto area = notesArea();
    const auto window = ClipWindow::of(*clip);
    const auto at = time.tick(static_cast<double>(to_.x - area.getX()));
    const auto cut = window.toSource(snapping(mods) ? time.snap(at, false) : at);
    const int startY = dragAnchorPoint().y;
    const int top = std::min(startY, to_.y), bottom = std::max(startY, to_.y);
    for (const auto &n : clip->notes) {
        const auto box = boxOf(n);
        if (!box || box->y > bottom || box->y + box->height <= top)
            continue;
        if (static_cast<double>(to_.x) <= box->x || static_cast<double>(to_.x) >= box->x + box->width)
            continue;
        if (cut > n.startTicks && cut < n.startTicks + n.durationTicks)
            trimPreview_.emplace_back(n.id, cut - n.startTicks);
    }
}
juce::Rectangle<int> NoteEditor::selectedVelocityFrame() const noexcept {
    const auto *clip = panel.details();
    const auto lane = velocityArea().withTrimmedTop(1);
    if (clip == nullptr || lane.isEmpty() || selected_.size() < 2 || shape_ != LaneShape::Pointer)
        return {};
    const double top = lane.getY() + 5, height = lane.getHeight() - 10;
    const auto window = ClipWindow::of(*clip);
    int left = 0, right = 0, high = 0, low = 0;
    bool any = false;
    for (const auto &stored : clip->notes) {
        if (!isSelected(stored.id))
            continue;
        const auto n = shown(stored);
        const int x = lane.getX() + static_cast<int>(std::clamp(time.x(window.toArrangement(n.startTicks)), -1e6, 1e6));
        const int y = static_cast<int>(velocityY(n.velocity, top, height));
        left = any ? std::min(left, x) : x;
        right = any ? std::max(right, x) : x;
        high = any ? std::min(high, y) : y;
        low = any ? std::max(low, y) : y;
        any = true;
    }
    return any ? juce::Rectangle<int>(left, high, std::max(1, right - left), std::max(1, low - high)) : juce::Rectangle<int>();
}
juce::Rectangle<int> NoteEditor::handleBox(LaneHandle handle) const noexcept {
    return handleBox(handle, selectedVelocityFrame());
}
juce::Rectangle<int> NoteEditor::handleBox(LaneHandle handle, juce::Rectangle<int> frame) const noexcept {
    if (frame.isEmpty() || handle == LaneHandle::None)
        return {};
    // Above the selection's frame: the tilt handles at its ends, Scale at its middle; Compress under Scale.
    const int y = std::max(velocityArea().getY() + 2, frame.getY() - 9);
    const int x = handle == LaneHandle::TiltLeft    ? frame.getX() - 3
                  : handle == LaneHandle::TiltRight ? frame.getRight() - 3
                                                    : frame.getCentreX() - 3;
    return {x, handle == LaneHandle::Compress ? y + 9 : y, 7, 7};
}
LaneHandle NoteEditor::handleAt(juce::Point<int> at) const noexcept {
    const auto frame = selectedVelocityFrame();
    for (const auto handle : {LaneHandle::TiltLeft, LaneHandle::TiltRight, LaneHandle::Scale, LaneHandle::Compress})
        if (const auto box = handleBox(handle, frame); !box.isEmpty() && box.expanded(2).contains(at))
            return handle;
    return LaneHandle::None;
}
void NoteEditor::handleDrag() {
    shapePreview_.clear();
    const auto *clip = panel.details();
    if (clip == nullptr)
        return;
    // The drag in lane units: up raises.
    const auto lane = velocityArea().withTrimmedTop(1);
    const double height = std::max(1, lane.getHeight() - 10);
    const double by = static_cast<double>(from_.y - to_.y) * 127. / height;
    std::int64_t first = 0, last = 0;
    double sum = 0, highest = 0;
    std::size_t count = 0;
    for (const auto &n : clip->notes) {
        if (!isSelected(n.id))
            continue;
        first = count == 0 ? n.startTicks : std::min(first, n.startTicks);
        last = count == 0 ? n.startTicks : std::max(last, n.startTicks);
        sum += n.velocity;
        highest = std::max(highest, static_cast<double>(n.velocity));
        ++count;
    }
    if (count == 0)
        return;
    const double mean = sum / static_cast<double>(count);
    for (const auto &n : clip->notes) {
        if (!isSelected(n.id))
            continue;
        const double t = last == first ? 0. : static_cast<double>(n.startTicks - first) / static_cast<double>(last - first);
        const double value = handleValue(handle_, n.velocity, t, by, mean, highest);
        shapePreview_.emplace_back(n.id, std::clamp(static_cast<int>(std::lround(value)), 1, 127));
    }
}
void NoteEditor::setDrawMode(bool on) {
    if (drawMode_ != on)
        panel.root.arrangement.canvas.cancelAutomationAddDrag();
    drawMode_ = on;
    if (on)
        trimMode_ = false;
    updateCursor();
    panel.repaint();
    panel.root.transport.draw.setToggleState(on, juce::dontSendNotification);
    panel.root.arrangement.canvas.repaint();
    panel.root.commands().manager.commandStatusChanged();
}
std::vector<std::int64_t> NoteEditor::drawnSteps() const {
    std::vector<std::int64_t> out;
    const auto *clip = panel.details();
    if (clip == nullptr || drag_ != Drag::Draw)
        return out;
    // Every grid step from where the stroke began to where it is, whichever way it went.
    const auto area = notesArea();
    const auto window = ClipWindow::of(*clip);
    const auto end = time.tick(static_cast<double>(to_.x - area.getX()));
    for (const auto at : gridLines(std::min(dragStartTick_, end), std::max(dragStartTick_, end)))
        out.push_back(window.toSource(at));
    return out;
}
std::vector<std::int64_t> NoteEditor::gridLines(std::int64_t from, std::int64_t to) const {
    // The grid's own lines, which restart at each bar line in meters other than 4/4 (manual 6.10).
    std::vector<std::int64_t> out;
    for (auto at = time.snap(from, false); at <= to && out.size() < 4096;) {
        out.push_back(at);
        const auto next = time.nextGridLine(at, true);
        if (next <= at)
            break;
        at = next;
    }
    return out;
}
std::vector<DrawnStep> NoteEditor::drawnMelody() const {
    std::vector<DrawnStep> out;
    const auto *clip = panel.details();
    if (clip == nullptr || drag_ != Drag::Draw)
        return out;
    const auto area = notesArea();
    const auto window = ClipWindow::of(*clip);
    const auto end = time.tick(static_cast<double>(to_.x - area.getX()));
    for (const auto at : gridLines(std::min(dragStartTick_, end), std::max(dragStartTick_, end))) {
        const auto crossed = lockedStroke_ ? melody_.end() : melody_.find(at);
        out.push_back({window.toSource(at), crossed != melody_.end() ? crossed->second : drawKey_});
    }
    return out;
}
void NoteEditor::drawFreehand() {
    const auto *clip = panel.details();
    if (clip == nullptr || drag_ != Drag::Draw || lockedStroke_)
        return;
    const auto area = notesArea();
    const auto key = keys.keyAt(std::clamp(to_.y - area.getY(), 0, std::max(0, area.getHeight() - 1)));
    if (!key)
        return;
    const auto at = time.snap(time.tick(static_cast<double>(to_.x - area.getX())), false);
    if (!melody_.empty()) {
        // The steps the pointer jumped over take the key it reached.
        for (const auto skipped : gridLines(std::min(lastStep_, at), std::max(lastStep_, at)))
            if (skipped != lastStep_ && skipped != at)
                melody_[skipped] = *key;
    }
    // The steps taken back (outside the first step to here) are forgotten.
    const auto first = time.snap(dragStartTick_, false);
    const auto low = std::min(first, at), high = std::max(first, at);
    std::erase_if(melody_, [low, high](const std::pair<const std::int64_t, int> &entry) {
        return entry.first < low || entry.first > high;
    });
    if (const auto was = melody_.find(at); was == melody_.end() || was->second != *key)
        audition(clip->trackId, *key);
    melody_[at] = *key;
    lastStep_ = at;
}
bool NoteEditor::scaleOn() const noexcept {
    const auto *clip = panel.details();
    return clip != nullptr && clip->scale.local;
}
void NoteEditor::setScaleFold(bool fold) {
    scaleFolded_ = fold && scaleOn();
    refold();
}
void NoteEditor::refold() {
    if (folded_) {
        setFold(true);
        return;
    }
    const auto *clip = panel.details();
    const int height = notesArea().getHeight();
    const bool was = keys.isFolded();
    if (!drumNames_.empty()) {
        keys.foldWhere([this](int key) { return drumNames_.contains(key); }, height);
    } else if (scaleFolded_ && scaleOn()) {
        // The scale's key tracks, and any that hold notes (manual 10.6).
        bool used[kNoteKeys] = {};
        for (const auto &n : clip->notes)
            if (n.key < kNoteKeys)
                used[n.key] = true;
        for (const auto &layer : panel.others())
            for (const auto &n : layer.details.notes)
                if (n.key < kNoteKeys)
                    used[n.key] = true;
        const int tonic = static_cast<int>(clip->scale.root);
        const auto mask = clip->scale.mask;
        keys.foldWhere([&](int key) { return used[key] || inScale(key, tonic, mask); }, height);
        if (!was) {
            // It opens on the notes, or around middle C.
            int low = kNoteKeys, high = -1;
            for (int key = 0; key < kNoteKeys; ++key)
                if (used[key]) {
                    low = std::min(low, key);
                    high = std::max(high, key);
                }
            if (high < 0)
                low = nearestInScale(60, tonic, mask), high = nearestInScale(71, tonic, mask);
            keys.show(low, high, height);
        }
    } else {
        keys.unfold(height);
        if (was) {
            auto every = clip != nullptr ? clip->notes : std::vector<engine::ClipNote>{};
            for (const auto &layer : panel.others())
                every.insert(every.end(), layer.details.notes.begin(), layer.details.notes.end());
            const auto range = keyRange(every);
            keys.show(range ? range->low : 60, range ? range->high : 71, height);
        }
    }
    repaint();
}
void NoteEditor::setFold(bool fold) {
    const auto *clip = panel.details();
    const int height = notesArea().getHeight();
    auto every = clip != nullptr ? clip->notes : std::vector<engine::ClipNote>{};
    for (const auto &layer : panel.others())
        every.insert(every.end(), layer.details.notes.begin(), layer.details.notes.end());
    if (fold && clip != nullptr && !every.empty()) {
        keys.fold(every, height);
        folded_ = true;
    } else {
        const bool was = folded_;
        folded_ = fold && clip != nullptr;
        if (!folded_ && (!drumNames_.empty() || (scaleFolded_ && scaleOn()))) {
            refold();
            return;
        }
        keys.unfold(height);
        // Unfolded, the notes come back into view.
        if (was && clip != nullptr)
            if (const auto range = keyRange(every))
                keys.show(range->low, range->high, height);
    }
    repaint();
}
void NoteEditor::zoomToNotes() {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return;
    if (const auto span = timeSelection(); span && !anySelected()) {
        time.fit(span->first, span->second + std::max<std::int64_t>(1, (span->second - span->first) / 24), notesArea().getWidth());
        panel.repaint(panel.gridBox());
        repaint();
        return;
    }
    std::vector<engine::ClipNote> shownNotes;
    for (const auto &n : clip->notes)
        if (selected_.empty() || isSelected(n.id))
            shownNotes.push_back(n);
    const auto range = keyRange(shownNotes);
    if (!range)
        return;
    std::int64_t from = shownNotes.front().startTicks, to = from;
    for (const auto &n : shownNotes) {
        from = std::min(from, n.startTicks);
        to = std::max(to, n.startTicks + n.durationTicks);
    }
    const auto window = ClipWindow::of(*clip);
    const auto area = notesArea();
    const auto margin = std::max<std::int64_t>(1, (to - from) / 24);
    updateTimeBounds();
    time.fit(std::max(time.minLeftTick(), window.toArrangement(from)), window.toArrangement(to) + margin, area.getWidth());
    panel.repaint(panel.gridBox());
    keys.show(range->low, range->high, area.getHeight());
    panel.repaint(panel.gridBox());
    repaint();
}
void NoteEditor::zoomBack() {
    time.back();
    panel.repaint(panel.gridBox());
    repaint();
}
bool NoteEditor::quantize() { return quantize(panel.quantizeSettings()); }
bool NoteEditor::quantize(QuantizeSettings settings) {
    const auto grid = panel.quantizeGrid();
    return commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
        // The grid's lines stand in the song; in the clip's own time one of them is the song's start.
        return quantizeNotes(of, ids, grid, ClipWindow::of(of).toSource(0), settings);
    }));
}
bool NoteEditor::splitOrChop() {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return false;
    const auto grid = gridTicks();
    if (anySelected())
        return commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return chopNotes(of, ids, grid, ClipWindow::of(of).toSource(0));
        }));
    const auto window = ClipWindow::of(*clip);
    if (const auto span = timeSelection())
        return commit(splitNotesAtEach(*clip, {window.toSource(span->first), window.toSource(span->second)}));
    if (!insert_)
        return false;
    return commit(splitNotesAt(*clip, window.toSource(*insert_)));
}
bool NoteEditor::join() {
    if (!anySelected())
        return false;
    return commit(across([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) { return joinNotes(of, ids); }));
}
bool NoteEditor::canFitToRange() const {
    return panel.details() != nullptr && (anySelected() || timeSelection().has_value());
}
std::optional<std::pair<std::int64_t, std::int64_t>> NoteEditor::selectedNoteSpan() const {
    std::int64_t from = std::numeric_limits<std::int64_t>::max(), to = std::numeric_limits<std::int64_t>::min();
    const auto take = [&](const engine::ClipDetails &of) {
        const auto *selection = selectionFor(of.id);
        if (!selection || selection->empty())
            return;
        const auto window = ClipWindow::of(of);
        for (const auto &n : of.notes)
            if (selection->contains(n.id)) {
                from = std::min(from, window.toArrangement(n.startTicks));
                to = std::max(to, window.toArrangement(n.startTicks + n.durationTicks));
            }
    };
    if (const auto *clip = panel.details())
        take(*clip);
    if (!panel.focus())
        for (const auto &layer : panel.others())
            take(layer.details);
    return from < to ? std::optional{std::pair{from, to}} : std::nullopt;
}
bool NoteEditor::fitToRange() {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return false;
    // The range, in the song's time: the time selection, else what the selected notes span together.
    auto range = timeSelection();
    if (!range)
        range = selectedNoteSpan();
    if (!range)
        return false;
    const bool chosen = anySelected();
    return commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
        const auto window = ClipWindow::of(of);
        const auto from = window.toSource(range->first), to = window.toSource(range->second);
        if (chosen)
            return fitNotesToRange(of, ids, from, to);
        // Time selected and no note: the notes that begin in it.
        std::vector<std::uint64_t> within;
        for (const auto &n : of.notes)
            if (n.startTicks >= from && n.startTicks < to)
                within.push_back(n.id);
        return fitNotesToRange(of, within, from, to);
    }));
}
std::vector<std::uint64_t> NoteEditor::notesInTime() const {
    std::vector<std::uint64_t> ids;
    const auto *clip = panel.details();
    const auto span = timeSelection();
    if (clip == nullptr || !span || anySelected())
        return ids;
    const auto window = ClipWindow::of(*clip);
    for (const auto &n : clip->notes)
        if (const auto at = window.toArrangement(n.startTicks); at >= span->first && at < span->second)
            ids.push_back(n.id);
    return ids;
}
bool NoteEditor::copySelected() {
    return copyOrCutSelected(false);
}
bool NoteEditor::cutSelected() {
    return copyOrCutSelected(true);
}
bool NoteEditor::copyOrCutSelected(bool cut) {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return false;
    // Count a time selection from its start. Explicitly selected notes are
    // counted from the earliest onset, in song time across the edited clips.
    const auto timed = notesInTime();
    const auto span = timed.empty() ? std::nullopt : timeSelection();
    std::vector<engine::ClipNote> copied;
    std::vector<std::int64_t> from;
    const auto take = [&](const engine::ClipDetails &of, auto includes) {
        const auto window = ClipWindow::of(of);
        for (const auto &note : of.notes)
            if (includes(note.id)) {
                copied.push_back(note);
                copied.back().startTicks = window.toArrangement(note.startTicks);
                from.push_back(of.id);
            }
    };
    if (span) {
        take(*clip, [&](auto id) { return std::find(timed.begin(), timed.end(), id) != timed.end(); });
    } else {
        const auto takeSelected = [&](const engine::ClipDetails &of) {
            if (const auto *selection = selectionFor(of.id); selection && !selection->empty())
                take(of, [&](auto id) { return selection->contains(id); });
        };
        takeSelected(*clip);
        if (!panel.focus())
            for (const auto &layer : panel.others())
                takeSelected(layer.details);
    }
    if (copied.empty())
        return false;
    auto first = span ? span->first : copied.front().startTicks;
    for (const auto &note : copied)
        first = std::min(first, note.startTicks);
    for (auto &note : copied)
        note.startTicks -= first;
    auto shown = panel.shownClips();
    const auto edited = clip->id;
    if (cut) {
        auto edit = span
            ? MultiEdit{deleteNotes(*clip, timed), {}}
            : across([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
                  return deleteNotes(of, ids);
              });
        for (auto &op : edit.edit.ops)
            op.label = edit.edit.ops.size() == 1 ? "Cut Note" : "Cut Notes";
        if (!commit(std::move(edit)))
            return false;
    }
    panel.noteClipboard = std::move(copied);
    panel.noteClipboardClips = std::move(from);
    panel.noteClipboardShown = std::move(shown);
    panel.noteClipboardEdited = edited;
    auto &commands = panel.root.commands();
    panel.noteClipboardGeneration = commands.clipboardWritten(AppCommands::ClipboardSource::Notes);
    return true;
}
bool NoteEditor::hasNoteCopy() const {
    return !panel.noteClipboard.empty() && panel.noteClipboardGeneration == panel.root.commands().clipboardGeneration();
}
bool NoteEditor::paste() {
    const auto *clip = panel.details();
    if (clip == nullptr || !hasNoteCopy())
        return false;
    // At the insert marker or the time selection's start, else at the clip's start; into the clip being edited.
    const auto window = ClipWindow::of(*clip);
    const auto span = timeSelection();
    const auto marker = span ? span->first : insert_.value_or(window.pos);
    // Notes cut or copied from several clips go back each into its own, while the same clips are
    // shown and the same one is being edited (manual 10.8); else all into the edited clip.
    const bool several = std::any_of(panel.noteClipboardClips.begin(), panel.noteClipboardClips.end(),
                                     [&](std::int64_t id) { return id != clip->id; });
    if (several && !panel.focus() && panel.noteClipboardClips.size() == panel.noteClipboard.size() &&
        panel.noteClipboardShown == panel.shownClips() && panel.noteClipboardEdited == clip->id) {
        const auto own = [&](std::int64_t id) {
            std::vector<engine::ClipNote> notes;
            for (std::size_t i = 0; i < panel.noteClipboard.size(); ++i)
                if (panel.noteClipboardClips[i] == id)
                    notes.push_back(panel.noteClipboard[i]);
            return notes;
        };
        auto all = pasteNotes(*clip, own(clip->id), window.toSource(marker));
        std::vector<std::pair<std::int64_t, std::vector<std::uint64_t>>> pasted;
        for (const auto &layer : panel.others()) {
            const auto notes = own(layer.details.id);
            if (notes.empty() || !all.refusal.empty())
                continue;
            auto part = pasteNotes(layer.details, notes, ClipWindow::of(layer.details).toSource(marker));
            if (!part.refusal.empty()) {
                all.refusal = std::move(part.refusal);
                break;
            }
            for (auto &o : part.ops)
                all.ops.push_back(std::move(o));
            pasted.emplace_back(layer.details.id, std::move(part.select));
        }
        for (auto &o : all.ops)
            o.label = "Paste Notes";
        if (!commit(std::move(all)))
            return false;
        // The pasted notes are the selection, in each clip.
        otherSelected_.clear();
        for (auto &entry : pasted)
            otherSelection(entry.first).set(std::move(entry.second));
        repaint();
        return true;
    }
    if (!commit(pasteNotes(*clip, panel.noteClipboard, window.toSource(marker))))
        return false;
    otherSelected_.clear();
    repaint();
    return true;
}
bool NoteEditor::duplicate() {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return false;
    if (!anySelected()) {
        // SC-233: time selected and no note: the notes that begin in it are copied to the time after
        // it, which becomes the time selected, as Live's Duplicate does.
        const auto span = timeSelection();
        if (!span)
            return false;
        const auto window = ClipWindow::of(*clip);
        const auto ids = notesInTime();
        const auto length = window.toSource(span->second) - window.toSource(span->first);
        if (!ids.empty() && !commit(copyNotes(*clip, ids, length, 0, ids.size() == 1 ? "Duplicate Note" : "Duplicate Notes")))
            return false;
        // The copies are not selected: the time after the selection is.
        selected_.clear();
        selectTime(span->second, span->second + (span->second - span->first));
        return true;
    }
    const auto range = selectedNoteSpan();
    if (!range)
        return false;
    const auto step = range->second - range->first;
    return commit(across([step](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
        return copyNotes(of, ids, step, 0, ids.size() == 1 ? "Duplicate Note" : "Duplicate Notes");
    }));
}
int NoteEditor::barsHeight() const noexcept {
    const auto count = panel.others().size();
    return count == 0 ? 0 : static_cast<int>(count + 1) * kLoopBarHeight + 2;
}
juce::Rectangle<int> NoteEditor::loopBar(std::size_t index) const noexcept {
    const auto *clip = index == 0 ? panel.details()
                                  : index <= panel.others().size() ? &panel.others()[index - 1].details : nullptr;
    if (clip == nullptr || barsHeight() == 0)
        return {};
    // Across the clip's place in the arrangement, as Live lays the bars out by time.
    const auto window = ClipWindow::of(*clip);
    const int from = kKeysWidth + static_cast<int>(std::clamp(time.x(window.pos), -1e6, 1e6));
    const int to = kKeysWidth + static_cast<int>(std::clamp(time.x(window.end()), -1e6, 1e6));
    return {from, static_cast<int>(index) * kLoopBarHeight + 1, std::max(2, to - from), kLoopBarHeight - 1};
}
std::int64_t NoteEditor::otherClipAt(juce::Point<int> at, std::uint64_t *note) const noexcept {
    const auto &others = panel.others();
    for (std::size_t i = 0; i < others.size(); ++i)
        if (loopBar(i + 1).contains(at))
            return others[i].details.id;
    if (panel.focus() || !notesArea().contains(at))
        return 0;
    for (auto layer = others.rbegin(); layer != others.rend(); ++layer)
        for (auto n = layer->details.notes.rbegin(); n != layer->details.notes.rend(); ++n)
            if (const auto box = boxOf(*n, layer->details); box && box->contains(at.x, at.y)) {
                if (note != nullptr)
                    *note = n->id;
                return layer->details.id;
            }
    return 0;
}
juce::Rectangle<int> NoteEditor::rulerArea() const noexcept {
    return {kKeysWidth, barsHeight(), std::max(0, getWidth() - kKeysWidth), kRulerHeight};
}
juce::Rectangle<int> NoteEditor::scrubArea() const noexcept {
    const auto ruler = rulerArea();
    return {ruler.getX(), ruler.getBottom(), ruler.getWidth(), kScrubHeight};
}
void NoteEditor::showNoteLanes(bool velocity, bool chance) {
    velocityLane_ = velocity;
    chanceLane_ = chance;
    chanceFocus_ = false;
    typedVelocity_.clear();
    if (!laneHeight_ && (velocity || chance)) laneHeight_ = kVelocityHeight;
    panel.resized();
    keys.clampScroll(notesArea().getHeight());
    panel.repaint();
}
juce::Rectangle<int> NoteEditor::chanceArea() const noexcept {
    const int room = getHeight() - scrubArea().getBottom() - kStretchHeight - kKeysFloor;
    if (!chanceLane_ || !laneHeight_ || room < kLaneFloor) return {};
    const int maxHeight = velocityLane_ && room >= 2*kLaneFloor ? room-kLaneFloor : room;
    const int h = std::clamp(velocityLane_ ? chanceHeight_ : laneHeight_, kLaneFloor, maxHeight);
    return {kKeysWidth, getHeight()-h, std::max(0,getWidth()-kKeysWidth), h};
}
juce::Rectangle<int> NoteEditor::velocityArea() const noexcept {
    // As high as its divider left it, while the key tracks keep their floor; with no room for both, no lane.
    // Hidden (its divider dragged to the foot, manual 10.1), no lane.
    const int bottom = getHeight() - chanceArea().getHeight();
    const int room = bottom - scrubArea().getBottom() - kStretchHeight - kKeysFloor;
    const int h = velocityLane_ && room >= kLaneFloor && laneHeight_ > 0 ? std::clamp(laneHeight_, kLaneFloor, room) : 0;
    return {kKeysWidth, bottom - h, std::max(0, getWidth() - kKeysWidth), h};
}
void NoteEditor::setLaneHeight(int height) {
    // Held to the room there is once the editor has a size; before that, kept as given. Dragged below
    // half its floor, the lane hides, as Live's divider shows or hides the lanes (manual 10.1).
    const int room = getHeight() - scrubArea().getBottom() - kStretchHeight - kKeysFloor;
    if (height < kLaneFloor / 2)
        laneHeight_ = 0;
    else
        laneHeight_ = getHeight() > 0 ? std::clamp(height, kLaneFloor, std::max(kLaneFloor, room)) : std::max(kLaneFloor, height);
    keys.clampScroll(notesArea().getHeight());
    repaint();
}
juce::Rectangle<int> NoteEditor::laneDivider() const noexcept {
    // A hidden lane keeps its divider at the editor's foot, to be dragged up again.
    if (laneHeight_ == 0)
        return {0, getHeight() - 3, getWidth(), 3};
    const auto lane = velocityArea().isEmpty() ? chanceArea() : velocityArea();
    return lane.isEmpty() ? lane : juce::Rectangle<int>(0, lane.getY() - 3, getWidth(), 6);
}
juce::Rectangle<int> NoteEditor::stretchArea() const noexcept {
    const auto scrub = scrubArea();
    return {scrub.getX(), scrub.getBottom(), scrub.getWidth(), kStretchHeight};
}
juce::Rectangle<int> NoteEditor::notesArea() const noexcept {
    const int bottom = getHeight() - velocityArea().getHeight() - chanceArea().getHeight();
    const int top = stretchArea().getBottom();
    return {kKeysWidth, top, std::max(0, getWidth() - kKeysWidth), std::max(0, bottom - top)};
}
juce::Rectangle<int> NoteEditor::keysArea() const noexcept {
    const auto n = notesArea();
    return {0, n.getY(), kKeysWidth, n.getHeight()};
}
std::optional<NoteBox> NoteEditor::boxOf(const engine::ClipNote &note) const noexcept {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return std::nullopt;
    return boxOf(note, *clip);
}
std::optional<NoteBox> NoteEditor::boxOf(const engine::ClipNote &note, const engine::ClipDetails &of) const noexcept {
    const auto y = keys.y(note.key);
    if (!y)
        return std::nullopt;
    const auto window = ClipWindow::of(of);
    const auto area = notesArea();
    const double x = time.x(window.toArrangement(note.startTicks));
    const double end = time.x(window.toArrangement(note.startTicks + note.durationTicks));
    return NoteBox{static_cast<double>(area.getX()) + x, std::max(1., end - x), area.getY() + *y, keys.keyHeight};
}
std::optional<juce::Range<int>> NoteEditor::loopBrace() const noexcept {
    const auto *clip = panel.details();
    if (clip == nullptr || loopLengthOf(*clip) <= 0)
        return std::nullopt;
    const auto window = ClipWindow::of(*clip);
    const auto ruler = rulerArea();
    const auto at = [&](std::int64_t source) {
        return ruler.getX() + static_cast<int>(std::clamp(time.x(window.toArrangement(source)), -1e6, 1e6));
    };
    if (loopPreview_)
        return juce::Range<int>(at(loopPreview_->first), at(loopPreview_->first + loopPreview_->second));
    return juce::Range<int>(at(clip->loopStartTicks), at(clip->loopStartTicks + loopLengthOf(*clip)));
}
void NoteEditor::Selection::set(std::vector<std::uint64_t> ids) {
    if (ids.empty()) {
        clear();
        return;
    }
    std::unordered_map<std::uint64_t, bool> index;
    index.reserve(ids.size());
    for (const auto id : ids)
        index.try_emplace(id, true);
    ids_.swap(ids);
    index_.swap(index);
}
void NoteEditor::Selection::replaceBand(const std::vector<std::uint64_t> &base, std::vector<std::uint64_t> &hits) {
    if (base.empty() && hits.empty()) {
        clear();
        return;
    }
    const auto unmark = [this] {
        for (auto &entry : index_)
            entry.second = false;
    };
    const auto dropUnmarked = [this] {
        std::erase_if(index_, [](const auto &entry) { return !entry.second; });
    };
    unmark();
    try {
        for (const auto id : base)
            index_[id] = true;
        // Leave the original anchor order in base, followed by the newly touched notes in clip order.
        std::erase_if(hits, [this](std::uint64_t id) { return std::exchange(index_[id], true); });
        ids_.resize(base.size() + hits.size());
    } catch (...) {
        // The previous ordered IDs still name the old selection if storage growth fails.
        unmark();
        for (const auto id : ids_)
            index_.find(id)->second = true;
        dropUnmarked();
        throw;
    }
    dropUnmarked();
    const auto afterBase = std::copy(base.begin(), base.end(), ids_.begin());
    std::copy(hits.begin(), hits.end(), afterBase);
}
void NoteEditor::Selection::add(std::uint64_t id) {
    if (const auto [at, added] = index_.try_emplace(id, true); added) {
        try {
            ids_.push_back(id);
        } catch (...) {
            index_.erase(at);
            throw;
        }
    }
}
void NoteEditor::Selection::erase(std::uint64_t id) noexcept {
    index_.erase(id);
    std::erase(ids_, id);
}
void NoteEditor::Selection::erase(const std::vector<std::uint64_t> &ids) noexcept {
    for (const auto id : ids)
        index_.erase(id);
    std::erase_if(ids_, [this](std::uint64_t id) { return !contains(id); });
}
void NoteEditor::Selection::clear() noexcept {
    ids_.clear();
    index_.clear();
}
void NoteEditor::Selection::prune(const engine::ClipDetails *clip) noexcept {
    if (!clip) {
        clear();
        return;
    }
    if (empty())
        return;
    for (auto &entry : index_)
        entry.second = false;
    for (const auto &note : clip->notes)
        if (const auto at = index_.find(note.id); at != index_.end())
            at->second = true;
    std::erase_if(ids_, [this](std::uint64_t id) { return !index_.find(id)->second; });
    std::erase_if(index_, [](const auto &entry) { return !entry.second; });
}
const NoteEditor::Selection *NoteEditor::selectionFor(std::int64_t clip) const noexcept {
    if (clip == panel.clip())
        return &selected_;
    const auto found = otherSelected_.find(clip);
    return found == otherSelected_.end() ? nullptr : &found->second;
}
const std::vector<std::uint64_t> &NoteEditor::selectedIn(std::int64_t clip) const noexcept {
    static const std::vector<std::uint64_t> none;
    const auto *selection = selectionFor(clip);
    return selection ? selection->ids() : none;
}
NoteEditor::Selection &NoteEditor::otherSelection(std::int64_t clip) {
    return otherSelected_.try_emplace(clip).first->second;
}
bool NoteEditor::anySelected() const noexcept {
    if (!selected_.empty())
        return true;
    if (panel.focus())
        return false;
    return std::any_of(otherSelected_.begin(), otherSelected_.end(), [](const auto &entry) { return !entry.second.empty(); });
}
void NoteEditor::rehome(std::int64_t from, std::int64_t to) {
    auto mine = std::move(selected_);
    selected_ = std::move(otherSelection(to));
    otherSelected_.erase(to);
    if (!mine.empty())
        otherSelection(from) = std::move(mine);
}
NoteEditor::MultiEdit NoteEditor::across(const Build &build) const {
    MultiEdit out;
    auto &all = out.edit;
    const auto *clip = panel.details();
    if (clip == nullptr)
        return out;
    // The edited clip first; then, with Focus off, every other shown clip that has notes selected.
    // One clip's refusal refuses the whole gesture.
    if (!selected_.empty() || !anySelected())
        all = build(*clip, selected());
    if (!all.refusal.empty() || panel.focus())
        return out;
    for (const auto &layer : panel.others()) {
        const auto &ids = selectedIn(layer.details.id);
        if (ids.empty())
            continue;
        auto part = build(layer.details, ids);
        if (!part.refusal.empty()) {
            all.ops.clear();
            all.refusal = std::move(part.refusal);
            out.otherSelect.clear();
            return out;
        }
        for (auto &o : part.ops)
            all.ops.push_back(std::move(o));
        out.otherSelect.emplace_back(layer.details.id, std::move(part.select));
    }
    return out;
}
std::optional<std::pair<std::int64_t, std::int64_t>> NoteEditor::timeSelection() const noexcept {
    if (!insert_ || !head_ || *head_ == *insert_)
        return std::nullopt;
    return std::pair{std::min(*insert_, *head_), std::max(*insert_, *head_)};
}
void NoteEditor::selectTime(std::int64_t from, std::int64_t to) {
    if (!panel.finishTool()) return;
    insert_ = from;
    head_ = to;
    if (from == to)
        head_.reset();
    repaint();
}
void NoteEditor::placeMarker(std::int64_t at, bool extend) {
    if (extend) {
        if (!insert_)
            insert_ = at;
        head_ = at;
        if (*head_ == *insert_)
            head_.reset();
    } else {
        insert_ = at;
        head_.reset();
    }
    // Kept in view.
    const auto area = notesArea();
    if (const double x = time.x(at); x < 0)
        time.pan(x - 24);
    else if (area.getWidth() > 0 && x > area.getWidth())
        time.pan(x - area.getWidth() + 24);
    repaint();
}
bool NoteEditor::toggleTimeAndNotes() {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return false;
    if (anySelected()) {
        // The notes give way to the time they occupy; a time selection that already holds them stays.
        std::int64_t from = std::numeric_limits<std::int64_t>::max(), to = std::numeric_limits<std::int64_t>::min(), last = to;
        const auto take = [&](const engine::ClipDetails &of) {
            const auto *selection = selectionFor(of.id);
            if (!selection || selection->empty())
                return;
            const auto window = ClipWindow::of(of);
            for (const auto &n : of.notes)
                if (selection->contains(n.id)) {
                    from = std::min(from, window.toArrangement(n.startTicks));
                    last = std::max(last, window.toArrangement(n.startTicks));
                    to = std::max(to, window.toArrangement(n.startTicks + n.durationTicks));
                }
        };
        take(*clip);
        if (!panel.focus())
            for (const auto &layer : panel.others())
                take(layer.details);
        if (from >= to)
            return false;
        if (const auto span = timeSelection(); !span || span->first > from || span->second <= last) {
            insert_ = from;
            head_ = to;
        }
        selected_.clear();
        otherSelected_.clear();
        repaint();
        return true;
    }
    const auto span = timeSelection();
    if (!span)
        return false;
    // The notes the time holds: those that begin inside it.
    const auto inside = [&](const engine::ClipDetails &of, const engine::ClipNote &n) {
        const auto at = ClipWindow::of(of).toArrangement(n.startTicks);
        return at >= span->first && at < span->second;
    };
    for (const auto &n : clip->notes)
        if (inside(*clip, n))
            selected_.add(n.id);
    if (!panel.focus())
        for (const auto &layer : panel.others())
            for (const auto &n : layer.details.notes)
                if (inside(layer.details, n))
                    otherSelection(layer.details.id).add(n.id);
    repaint();
    return true;
}
void NoteEditor::invertSelection() {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return;
    const auto invert = [](Selection &selection, const engine::ClipDetails &of) {
        std::vector<std::uint64_t> inverted;
        for (const auto &n : of.notes)
            if (!selection.contains(n.id))
                inverted.push_back(n.id);
        selection.set(std::move(inverted));
    };
    invert(selected_, *clip);
    if (!panel.focus())
        for (const auto &layer : panel.others())
            invert(otherSelection(layer.details.id), layer.details);
    repaint();
}
std::unique_ptr<juce::AccessibilityHandler> NoteEditor::createAccessibilityHandler() {
    struct Handler final : juce::AccessibilityHandler {
        explicit Handler(NoteEditor &owner) : AccessibilityHandler(owner, juce::AccessibilityRole::list),
                                              editor(owner) {}
        juce::String getDescription() const override { return editor.reading(); }
        NoteEditor &editor;
    };
    return std::make_unique<Handler>(*this);
}
void NoteEditor::focusGained(FocusChangeType cause) {
    if (cause != focusChangedByMouseClick)
        panel.root.announce(reading());
}
juce::String NoteEditor::reading() const {
    const auto *clip = panel.details();
    if (!clip) return {};
    const auto &reader = panel.root.reader();
    const auto *tempo = reader.tempo();
    const bool seconds = tempo != nullptr && panel.root.commands().speaks(AppCommands::SpeakSeconds);
    const auto position = [&](std::int64_t tick) {
        if (seconds)
            return juce::String(tempo->ticksToSeconds(tick), 3) + " seconds";
        const auto at = barPosition(tick, reader.meters());
        return juce::String(at.bar) + "." + juce::String(at.beat) + "." + juce::String(at.sixteenth);
    };
    if (selected_.empty()) {
        if (const auto span = timeSelection())
            return "Time Selection " + position(span->first) + " to " + position(span->second);
        if (insert_) return "Insert Mark " + position(*insert_);
        return {};
    }
    const auto *note = note_edits_detail::find(*clip, isSelected(anchor_) ? anchor_ : selected().back());
    if (!note) return {};
    const auto window = ClipWindow::of(*clip);
    const auto begin = window.toArrangement(note->startTicks);
    const auto end = window.toArrangement(note->startTicks + note->durationTicks);
    auto words = juce::String(named(note->key));
    if (panel.root.commands().speaks(AppCommands::SpeakExtendedMidiNotes))
        words += ", " + position(begin) + " to " + position(end) +
                 ", velocity " + juce::String(static_cast<int>(note->velocity));
    if (!note->active) words += ", muted";
    if (selected().size() > 1) words += ", " + juce::String(static_cast<int>(selected().size())) + " selected";
    return words;
}
bool NoteEditor::walk(bool sideways, bool forward, bool extend) {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return false;
    const auto window = ClipWindow::of(*clip);
    if (selected_.empty()) {
        if (sideways) {
            // The insert marker, or the time selection's moving end, to the next note edge.
            const auto from = extend ? head_.value_or(insert_.value_or(window.pos)) : insert_.value_or(window.pos);
            std::optional<std::int64_t> best;
            for (const auto &n : clip->notes)
                for (const auto edge : {window.toArrangement(n.startTicks), window.toArrangement(n.startTicks + n.durationTicks)})
                    if ((forward ? edge > from : edge < from) && (!best || (forward ? edge < *best : edge > *best)))
                        best = edge;
            if (best) {
                if (extend && !insert_)
                    insert_ = window.pos;
                placeMarker(*best, extend);
                panel.root.announce(reading());
            }
            return true;
        }
        // The note nearest the insert marker.
        const auto at = insert_.value_or(window.pos);
        const engine::ClipNote *nearest = nullptr;
        for (const auto &n : clip->notes)
            if (nearest == nullptr ||
                std::abs(window.toArrangement(n.startTicks) - at) < std::abs(window.toArrangement(nearest->startTicks) - at))
                nearest = &n;
        if (nearest != nullptr) {
            selected_.set({nearest->id});
            anchor_ = nearest->id;
            panel.root.announce(reading());
        }
        repaint();
        return true;
    }
    // From the note last picked: the next or the previous in time, or on its own key.
    const auto *from = note_edits_detail::find(*clip, isSelected(anchor_) ? anchor_ : selected().back());
    if (from == nullptr)
        return true;
    const auto before = [](const engine::ClipNote &a, const engine::ClipNote &b) {
        return a.startTicks != b.startTicks ? a.startTicks < b.startTicks : a.key != b.key ? a.key < b.key : a.id < b.id;
    };
    // Growing in the opposite direction starts from the other end of the selection.
    if (extend && !sideways)
        for (const auto &n : clip->notes)
            if (isSelected(n.id) && (forward ? before(*from, n) : before(n, *from)))
                from = &n;
    const engine::ClipNote *next = nullptr;
    for (const auto &n : clip->notes) {
        if (n.id == from->id || (sideways && n.key != from->key))
            continue;
        if (forward ? !before(*from, n) : !before(n, *from))
            continue;
        if (next == nullptr || (forward ? before(n, *next) : before(*next, n)))
            next = &n;
    }
    if (next != nullptr) {
        if (!extend) {
            selected_.clear();
            otherSelected_.clear();
        }
        selected_.add(next->id);
        anchor_ = next->id;
        head_.reset();
        panel.root.announce(reading());
    }
    repaint();
    return true;
}
int NoteEditor::markerX(bool end) const noexcept {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return 0;
    const auto window = ClipWindow::of(*clip);
    auto source = end ? endMarkerOf(*clip) : clip->startMarkerTicks;
    if (markerPreview_ && rulerDrag_ == (end ? RulerPart::EndMarker : RulerPart::StartMarker))
        source = *markerPreview_;
    return rulerArea().getX() + static_cast<int>(std::clamp(time.x(window.toArrangement(source)), -1e6, 1e6));
}
NoteEditor::RulerPart NoteEditor::rulerPartAt(juce::Point<int> at) const noexcept {
    const auto *clip = panel.details();
    const auto ruler = rulerArea();
    if (clip == nullptr || !ruler.contains(at))
        return RulerPart::None;
    // The brace has the ruler's upper half, the markers its lower.
    if (at.y < ruler.getY() + ruler.getHeight() / 2) {
        if (const auto brace = loopBrace()) {
            const int toStart = std::abs(at.x - brace->getStart()), toEnd = std::abs(at.x - brace->getEnd());
            if (std::min(toStart, toEnd) <= 4)
                return toEnd <= toStart ? RulerPart::LoopEnd : RulerPart::LoopStart;
            if (at.x > brace->getStart() && at.x < brace->getEnd())
                return RulerPart::Loop;
        }
        return RulerPart::None;
    }
    const int toStart = std::abs(at.x - markerX(false)), toEnd = std::abs(at.x - markerX(true));
    if (std::min(toStart, toEnd) > 6)
        return RulerPart::None;
    return toEnd < toStart ? RulerPart::EndMarker : RulerPart::StartMarker;
}
void NoteEditor::rulerDrag(const juce::ModifierKeys &mods) {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return;
    const auto window = ClipWindow::of(*clip);
    // The handle follows the pointer's distance in song time, including any scroll.
    const double moved = dragDistanceTicks();
    const auto destination = [&](std::int64_t source) {
        const auto raw = window.toArrangement(source) + std::llround(moved);
        if (!snapping(mods)) return window.toSource(raw);
        const auto below = time.snap(raw, false), above = time.snap(raw, true);
        return window.toSource(raw - below <= above - raw ? below : above);
    };
    const auto step = static_cast<double>(gridTicks());
    const auto by = snapping(mods) ? static_cast<std::int64_t>(std::llround(moved / step) * static_cast<long long>(step))
                                   : static_cast<std::int64_t>(std::llround(moved));
    const auto start = clip->loopStartTicks, length = loopLengthOf(*clip);
    loopPreview_.reset();
    markerPreview_.reset();
    if (moved == 0)
        return;
    switch (rulerDrag_) {
    case RulerPart::LoopStart: {
        const auto to = std::clamp<std::int64_t>(destination(start), 0, start + length - 1);
        loopPreview_ = {to, start + length - to};
        break;
    }
    case RulerPart::LoopEnd:
        loopPreview_ = {start, std::max<std::int64_t>(1, destination(start + length) - start)};
        break;
    case RulerPart::Loop:
        loopPreview_ = {std::max<std::int64_t>(0, start + by), length};
        break;
    case RulerPart::StartMarker:
        markerPreview_ = std::clamp<std::int64_t>(destination(clip->startMarkerTicks), 0, endMarkerOf(*clip) - 1);
        break;
    case RulerPart::EndMarker:
        markerPreview_ = std::max(destination(endMarkerOf(*clip)), clip->startMarkerTicks + 1);
        break;
    case RulerPart::None:
        break;
    }
}
bool NoteEditor::hasRulerDrag() const noexcept {
    const auto *clip = panel.details();
    return drag_ == Drag::Ruler && clip != nullptr && clip->id == rulerClip_ &&
           rulerGeneration_ == panel.root.committedGeneration();
}
bool NoteEditor::cancelRulerDrag() {
    const bool had = drag_ == Drag::Ruler;
    const bool preview = rulerDrag_ != RulerPart::None || loopPreview_.has_value() || markerPreview_.has_value();
    if (!had && !preview)
        return false;
    const bool active = hasRulerDrag();
    if (had)
        drag_ = Drag::None;
    rulerDrag_ = RulerPart::None;
    if (active)
        picked_ = priorPicked_;
    else if (!panel.details() || panel.details()->id != rulerClip_)
        picked_ = RulerPart::None;
    priorPicked_ = RulerPart::None;
    loopPreview_.reset();
    markerPreview_.reset();
    panel.root.refreshHistoryControls();
    repaint();
    return active;
}
void NoteEditor::visibilityChanged() {
    if (!isVisible())
        cancelDrags();
}
bool NoteEditor::rulerKey(const juce::KeyPress &k) {
    const auto *clip = panel.details();
    if (clip == nullptr || picked_ == RulerPart::None)
        return false;
    const auto code = k.getKeyCode();
    const auto mods = k.getModifiers();
    if (code == juce::KeyPress::escapeKey) {
        if (cancelRulerDrag())
            return true;
        picked_ = RulerPart::None;
        repaint();
        return true;
    }
    if (picked_ == RulerPart::Loop && k == juce::KeyPress('d', juce::ModifierKeys::commandModifier, 0)) {
        duplicateLoop();
        return true;
    }
    const bool sideways = code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey;
    const bool upDown = code == juce::KeyPress::upKey || code == juce::KeyPress::downKey;
    if (!sideways && !upDown)
        return false;
    const auto window = ClipWindow::of(*clip);
    if (picked_ == RulerPart::Loop) {
        // SC-235: Alt and Shift leave the brace's arrow steps unchanged.
        const auto key = code == juce::KeyPress::leftKey    ? BraceKey::Left
                         : code == juce::KeyPress::rightKey ? BraceKey::Right
                         : code == juce::KeyPress::upKey    ? BraceKey::Up
                                                            : BraceKey::Down;
        const auto from = window.toArrangement(clip->loopStartTicks);
        const auto to = braceKey(LoopRange{from, from + loopLengthOf(*clip)}, key, mods.isCommandDown(),
                                 [this](std::int64_t tick, bool forward) { return time.nextGridLine(tick, forward); });
        if (to)
            panel.commit(setClipLoop(*clip, window.toSource(to->start), to->length()));
        return true;
    }
    if (!sideways || mods.isCommandDown() || mods.isShiftDown())
        return true;
    // A marker: by the grid; with Alt/Option, the whole region, both markers together.
    const auto by = code == juce::KeyPress::rightKey ? gridTicks() : -gridTicks();
    const auto start = clip->startMarkerTicks, end = endMarkerOf(*clip);
    if (!mods.isAltDown()) {
        panel.commit(picked_ == RulerPart::StartMarker ? setClipStart(*clip, start + by) : setClipEnd(*clip, end + by));
        return true;
    }
    // The one that leads goes first, so the region is never empty between the two ops.
    auto moved = *clip;
    TrackEdit both;
    if (by > 0) {
        both = setClipEnd(*clip, end + by);
        moved.endMarkerTicks = end + by;
    } else {
        both = setClipStart(*clip, start + by);
        moved.startMarkerTicks = start + by;
    }
    if (both.refusal.empty()) {
        auto second = by > 0 ? setClipStart(moved, start + by) : setClipEnd(moved, end + by);
        both.refusal = std::move(second.refusal);
        for (auto &o : second.ops)
            both.ops.push_back(std::move(o));
        for (auto &o : both.ops)
            o.label = "Move Clip Region";
    }
    panel.commit(std::move(both));
    return true;
}
// ---- The Velocity lane as Live's (manual 10.5.12) ----------------------------------------------
juce::Rectangle<int> NoteEditor::readoutBox() const noexcept {
    const auto lane = velocityArea();
    return lane.isEmpty() ? juce::Rectangle<int>() : juce::Rectangle<int>(2, lane.getY() + 35, kKeysWidth - 5, 12);
}
juce::String NoteEditor::velocityReadout() const {
    if (!chanceFocus_ && typedVelocity_.isNotEmpty())
        return typedVelocity_;
    const auto *clip = panel.details();
    if (clip == nullptr || selected_.empty())
        return {};
    int low = 128, high = 0;
    for (const auto &n : clip->notes)
        if (isSelected(n.id)) {
            const int v = shown(n).velocity;
            low = std::min(low, v);
            high = std::max(high, v);
        }
    if (low > high)
        return {};
    return low == high ? juce::String(low) : juce::String(low) + " - " + juce::String(high);
}
bool NoteEditor::groupNotes(int item) {
    const auto* clip = panel.details();
    if (!clip || !contextEntry(item).enabled) return false;
    const auto picked = note_edits_detail::pick(*clip, selected());
    if (picked.empty()) return false;
    const bool remove = item == kUngroupNotes;
    if (!remove) lastPlayOne_ = item == kPlayOne;
    const auto group = remove ? 0 : note_edits_detail::CopiedGroups(*clip).fresh();
    NoteEdit edit;
    edit.select = selected();
    auto entries = Payload::array();
    for (const auto* note : picked) {
        if (remove && !note->variation.group) continue;
        Payload data{{"note",note->id},{"group",group},
                     {"mode",remove ? "" : lastPlayOne_ ? "one" : "all"}};
        if (!remove) data["prob"] = picked.front()->probability;
        entries.push_back(std::move(data));
    }
    if (!entries.empty()) edit.ops.push_back(note_edits_detail::op("note.setVariation",
        {{"clip",clip->id},{"notes",std::move(entries)}},remove ? "Ungroup Notes" : "Group Notes"));
    return commit(std::move(edit));
}
std::vector<const engine::ClipNote*> NoteEditor::chanceTargets(bool allIfEmpty) const {
    std::vector<const engine::ClipNote*> result;
    const auto* clip = panel.details();
    if (!clip) return result;
    std::unordered_set<std::int64_t> groups;
    for (const auto& n : clip->notes)
        if (isSelected(n.id) && n.variation.group) groups.insert(n.variation.group);
    for (const auto& n : clip->notes)
        if (isSelected(n.id) || groups.contains(n.variation.group) || (allIfEmpty && !anySelected()))
            result.push_back(&n);
    return result;
}
bool NoteEditor::applyVariation(const VariationValues& values, bool chance) {
    const auto* clip = panel.details();
    if (!clip || (!chance && !clip->variationsAvailable)) return false;
    NoteEdit edit;
    edit.select = selected();
    auto entries = Payload::array();
    const std::map<std::uint64_t,int> changes(values.begin(),values.end());
    for (const auto& note : clip->notes) {
        const auto it = changes.find(note.id);
        if (it == changes.end()) continue;
        const int value = chance ? std::clamp(it->second,0,10000)
                                 : std::clamp(it->second,1-note.velocity,127-note.velocity);
        if (value == (chance ? note.probability : note.variation.deviation)) continue;
        entries.push_back({{"note",note.id},{chance ? "prob" : "deviation",value}});
    }
    if (!entries.empty()) edit.ops.push_back(note_edits_detail::op("note.setVariation",
        {{"clip",clip->id},{"notes",std::move(entries)}}, chance ? "Change Chance" : "Velocity Deviation"));
    return commit(std::move(edit));
}
void NoteEditor::changeChance(int value, bool relative) {
    applyAcross([value, relative](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
        NoteEdit edit;
        edit.refusal = note_edits_detail::closed(of);
        if (!edit.refusal.empty() || ids.empty())
            return edit;
        edit.select = ids;
        std::unordered_set<std::int64_t> groups;
        for (const auto *n : note_edits_detail::pick(of, ids))
            if (n->variation.group)
                groups.insert(n->variation.group);
        const std::unordered_set<std::uint64_t> targets(ids.begin(), ids.end());
        auto entries = Payload::array();
        for (const auto &n : of.notes) {
            if (!targets.contains(n.id) && !groups.contains(n.variation.group))
                continue;
            const int next = std::clamp(value * 100 + (relative ? n.probability : 0), 0, 10000);
            if (next != n.probability)
                entries.push_back({{"note", n.id}, {"prob", next}});
        }
        if (!entries.empty())
            edit.ops.push_back(note_edits_detail::op("note.setVariation",
                                                     {{"clip", of.id}, {"notes", std::move(entries)}},
                                                     "Change Chance"));
        return edit;
    });
}
juce::String NoteEditor::chanceReadout() const {
    if (chanceFocus_ && typedVelocity_.isNotEmpty()) return typedVelocity_ + "%";
    int low = 101, high = -1;
    for (const auto* n : chanceTargets()) {
        const int value = (shown(*n).probability + 50) / 100;
        low = std::min(low,value);
        high = std::max(high,value);
    }
    if (high < low) return {};
    return (low == high ? juce::String(low) : juce::String(low) + "-" + juce::String(high)) + "%";
}
int NoteEditor::chanceAt(int y) const {
    const auto lane = chanceArea().withTrimmedTop(1);
    const auto height = std::max(1,lane.getHeight()-10);
    return std::clamp(juce::roundToInt(100.0*(lane.getBottom()-5-y)/height),0,100);
}
const engine::ClipNote* NoteEditor::markerAt(juce::Point<int> at, bool chance) const {
    const auto* clip = panel.details();
    const auto lane = chance ? chanceArea() : velocityArea();
    if (!clip || !lane.contains(at)) return nullptr;
    const auto window = ClipWindow::of(*clip);
    const engine::ClipNote* best = nullptr;
    double nearest = 6, vertical = 0;
    std::unordered_set<std::int64_t> groups;
    for (const auto& n : clip->notes) {
        if (chance && n.variation.group && !groups.insert(n.variation.group).second) continue;
        const double d = std::abs(lane.getX()+time.x(window.toArrangement(n.startTicks))-at.x);
        const double dy = chance ? std::abs(n.probability - 100*chanceAt(at.y))
                                 : std::abs(n.velocity - velocityAt(at.y,lane.getY()+6,lane.getHeight()-11));
        const bool sameX = best != nullptr && d == nearest;
        const bool closerY = sameX && (dy < vertical ||
            (dy == vertical && isSelected(n.id) && !isSelected(best->id)));
        if (d < nearest || closerY) {
            nearest = d;
            vertical = dy;
            best = &n;
        }
    }
    return best;
}
void NoteEditor::beginVelocityDrag(bool byNote) {
    const auto *clip = panel.details();
    shapePreview_.clear();
    otherShapePreview_.clear();
    velocityByNote_ = byNote;
    velocityLast_ = 0;
    if (clip == nullptr)
        return;
    for (const auto &n : clip->notes)
        if (isSelected(n.id))
            shapePreview_.emplace_back(n.id, static_cast<int>(n.velocity));
    if (!panel.focus())
        for (const auto &layer : panel.others()) {
            const auto *selection = selectionFor(layer.details.id);
            if (!selection || selection->empty())
                continue;
            auto &preview = otherShapePreview_[layer.details.id];
            for (const auto &n : layer.details.notes)
                if (selection->contains(n.id))
                    preview.emplace_back(n.id, static_cast<int>(n.velocity));
        }
    // In the lane the marker held goes to the pointer; on a note the drag counts from where it began.
    if (const auto *held = note_edits_detail::find(*clip, anchor_); held != nullptr && !byNote)
        velocityLast_ = held->velocity;
    drag_ = Drag::Velocity;
}
void NoteEditor::velocityDrag() {
    // In the lane the marker held follows the pointer, and the others move as far as it does: one
    // that reaches the top or the foot waits there, so the marker farthest from an end, dragged to
    // it and back, gives them all one value. On a note the drag counts a value a pixel.
    int target = from_.y - to_.y;
    if (!velocityByNote_) {
        const auto lane = velocityArea().withTrimmedTop(1);
        target = velocityAt(to_.y, lane.getY() + 5, lane.getHeight() - 10);
    }
    const int step = target - velocityLast_;
    velocityLast_ = target;
    for (auto &entry : shapePreview_)
        entry.second = std::clamp(entry.second + step, 1, 127);
    for (auto &[clipId, entries] : otherShapePreview_) {
        (void)clipId;
        for (auto &entry : entries)
            entry.second = std::clamp(entry.second + step, 1, 127);
    }
}
void NoteEditor::laneDrawStroke(const juce::ModifierKeys &mods) {
    const auto *clip = panel.details();
    const auto lane = velocityArea().withTrimmedTop(1);
    if (clip == nullptr || lane.isEmpty())
        return;
    // From where the pointer last was to where it is, so a fast stroke misses no step: the value
    // at a place along it is the stroke's height there.
    const auto a = std::exchange(laneLast_, to_), b = to_;
    const auto valueAt = [&](double x) {
        const double t = a.x == b.x ? 1. : std::clamp((x - a.x) / static_cast<double>(b.x - a.x), 0., 1.);
        return velocityAt(a.y + t * (b.y - a.y), lane.getY() + 5, lane.getHeight() - 10);
    };
    const int left = std::min(a.x, b.x), right = std::max(a.x, b.x);
    const bool snapped = snapping(mods);
    const auto from = snapped ? time.snap(time.tick(static_cast<double>(std::max(0, left - lane.getX()))), false) : std::int64_t{0};
    const auto to = snapped ? time.nextGridLine(time.snap(time.tick(static_cast<double>(std::max(0, right - lane.getX()))), false), true) : std::int64_t{0};
    const auto strokeClip = [&](const engine::ClipDetails &of, bool allowAll, const Selection *selection,
                                std::vector<std::pair<std::uint64_t, int>> &preview) {
        const auto window = ClipWindow::of(of);
        const auto set = [&](std::uint64_t id, int value) {
            for (auto &entry : preview)
                if (entry.first == id) {
                    entry.second = value;
                    return;
                }
            preview.emplace_back(id, value);
        };
        const auto include = [&](const engine::ClipNote &n) {
            return allowAll || (selection != nullptr && selection->contains(n.id));
        };
        if (snapped) {
            for (const auto &n : of.notes) {
                const auto start = window.toArrangement(n.startTicks);
                if (!include(n) || start < from || start >= to)
                    continue;
                const double x = std::clamp(lane.getX() + time.x(start), static_cast<double>(left), static_cast<double>(right));
                set(n.id, valueAt(x));
            }
            return;
        }
        for (const auto &n : of.notes)
            if (const double x = lane.getX() + time.x(window.toArrangement(n.startTicks)); include(n) && x >= left - 5 && x <= right + 5)
                set(n.id, valueAt(x));
    };
    strokeClip(*clip, !anySelected(), &selected_, shapePreview_);
    if (!panel.focus())
        for (const auto &layer : panel.others())
            if (const auto *selection = selectionFor(layer.details.id); selection != nullptr && !selection->empty())
                strokeClip(layer.details, false, selection, otherShapePreview_[layer.details.id]);
}
std::uint64_t NoteEditor::statusStamp() const noexcept {
    // The selection, the time selection and whatever a held drag is previewing.
    std::uint64_t stamp = 1469598103934665603ull;
    const auto mix = [&stamp](std::uint64_t value) { stamp = (stamp ^ value) * 1099511628211ull; };
    for (const auto id : selected())
        mix(id);
    mix(selected_.size());
    mix(static_cast<std::uint64_t>(insert_.value_or(-1)));
    mix(static_cast<std::uint64_t>(head_.value_or(-1)));
    mix(static_cast<std::uint64_t>(drag_));
    mix(static_cast<std::uint64_t>(dragTicks_));
    mix(static_cast<std::uint64_t>(dragKeys_));
    mix(static_cast<std::uint64_t>(dragRows_));
    // The Clip View Selector frames what the editor shows.
    mix(static_cast<std::uint64_t>(time.tick(0.)));
    mix(static_cast<std::uint64_t>(std::llround(time.scale * 1024.)));
    for (const auto &entry : shapePreview_)
        mix(entry.first * 131 + static_cast<std::uint64_t>(entry.second));
    return stamp;
}
juce::String NoteEditor::statusText(const std::vector<textproj::Meter> &meters) const {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return {};
    const auto where = [&meters](std::int64_t tick) {
        const auto at = barPosition(tick, meters);
        return juce::String(at.bar) + "." + juce::String(at.beat) + "." + juce::String(at.sixteenth);
    };
    const auto length = [&meters](std::int64_t from, std::int64_t to) {
        const auto span = barSpan(from, to - from, meters);
        return juce::String(span.bar) + "." + juce::String(span.beat) + "." + juce::String(span.sixteenth);
    };
    const auto window = ClipWindow::of(*clip);
    std::int64_t from = std::numeric_limits<std::int64_t>::max(), to = std::numeric_limits<std::int64_t>::min();
    std::int64_t group = 0;
    bool mixed = false, playOne = false;
    int lowKey = 128, highKey = -1, lowVelocity = 128, highVelocity = -1, lowChance = 100000, highChance = -1, count = 0;
    for (const auto &stored : clip->notes) {
        if (!isSelected(stored.id))
            continue;
        const auto n = shown(stored);
        ++count;
        from = std::min(from, window.toArrangement(n.startTicks));
        to = std::max(to, window.toArrangement(n.startTicks + n.durationTicks));
        lowKey = std::min<int>(lowKey, n.key);
        highKey = std::max<int>(highKey, n.key);
        lowVelocity = std::min<int>(lowVelocity, n.velocity);
        highVelocity = std::max<int>(highVelocity, n.velocity);
        lowChance = std::min<int>(lowChance, n.probability);
        highChance = std::max<int>(highChance, n.probability);
        if (count > 1 && group != n.variation.group) mixed = true;
        if (n.variation.group) { group = n.variation.group; playOne = n.variation.playOne; }
    }
    if (count == 0) {
        if (const auto span = timeSelection())
            return "Time Selection   Start: " + where(span->first) + "   End: " + where(span->second) + "   Length: " +
                   length(span->first, span->second);
        return {};
    }
    const auto percent = [](int basisPoints) { return juce::String((basisPoints + 50) / 100) + "%"; };
    const auto pitch = lowKey == highKey ? juce::String(named(lowKey)) + " (" + juce::String(lowKey) + ")"
                                         : juce::String(named(lowKey)) + " - " + juce::String(named(highKey));
    return "Note Selection   Time: " + where(from) + " - " + where(to) + " (" + length(from, to) + ")   Pitch: " + pitch +
           "   Velocity: " + (lowVelocity == highVelocity ? juce::String(lowVelocity) : juce::String(lowVelocity) + " - " + juce::String(highVelocity)) +
           "   Probability: " + (lowChance == highChance ? percent(lowChance) : percent(lowChance) + " - " + percent(highChance)) +
           (group ? mixed ? "   Group *" : playOne ? "   Play One" : "   Play All" : "");
}
juce::Colour NoteEditor::noteFill(const engine::ClipNote &note) const {
    if (!note.active)
        return look::mutedClip;
    const auto *clip = panel.details();
    const int velocity = std::clamp<int>(note.velocity, 1, 127);
    switch (noteColours) {
    case NoteColours::Velocity:
        return juce::Colour::fromHSV(0.62f * static_cast<float>(127 - velocity) / 126.f, 0.62f, 0.95f, 1.f);
    case NoteColours::Pitch:
        return juce::Colour::fromHSV(static_cast<float>(note.key % 12) / 12.f, 0.5f, 0.95f, 1.f);
    case NoteColours::Channel:
        return juce::Colour::fromHSV(static_cast<float>(note.channel % 16) / 16.f, 0.58f, 0.92f, 1.f);
    case NoteColours::Degree: {
        if (clip == nullptr || !inScale(note.key, static_cast<int>(clip->scale.root), clip->scale.mask))
            return look::noteOutOfScale;
        // Which degree of the scale it is, and of how many.
        const int above = (note.key % 12 + 12 - static_cast<int>(clip->scale.root) % 12) % 12;
        int degree = 0, degrees = 0;
        for (int step = 0; step < 12; ++step)
            if (((clip->scale.mask >> step) & 1) != 0) {
                if (step < above)
                    ++degree;
                ++degrees;
            }
        return juce::Colour::fromHSV(static_cast<float>(degree) / static_cast<float>(std::max(1, degrees)), 0.55f, 0.95f, 1.f);
    }
    case NoteColours::Clip:
        break;
    }
    // Live's: the clip's colour, paler as the velocity falls.
    return panel.colour().interpolatedWith(look::textBright, 0.55f * static_cast<float>(127 - velocity) / 126.f);
}
// ---- Getting about (manual 8.7, 10.2) ----------------------------------------------------------
void NoteEditor::updateTimeBounds() noexcept {
    std::int64_t earliest = 0;
    const auto include = [&](const engine::ClipDetails &of) {
        const auto window = ClipWindow::of(of);
        const auto [from, to] = visibleClipRange(of);
        (void)to;
        earliest = std::min(earliest, from);
        earliest = std::min(earliest, window.toArrangement(0));
        for (const auto &n : of.notes)
            earliest = std::min(earliest, window.toArrangement(n.startTicks));
    };
    if (const auto *clip = panel.details())
        include(*clip);
    for (const auto &layer : panel.others())
        include(layer.details);
    time.minLeft = earliest < 0 ? static_cast<double>(earliest) / textproj::kPPQ : 0.;
    if (time.left < time.minLeft)
        time.left = time.minLeft;
}
void NoteEditor::fitWidth() {
    const auto *clip = panel.details();
    const auto area = notesArea();
    if (clip == nullptr || area.getWidth() <= 0)
        return;
    updateTimeBounds();
    auto [from, to] = visibleClipRange(*clip);
    for (const auto &layer : panel.others()) {
        const auto [otherFrom, otherTo] = visibleClipRange(layer.details);
        from = std::min(from, otherFrom);
        to = std::max(to, otherTo);
    }
    const auto length = std::max<std::int64_t>(textproj::kPPQ, to - from);
    time.fit(from, from + length + length / 24, area.getWidth());
    panel.root.arrangement.followPaused = true;
    panel.repaint(panel.gridBox());
    repaint();
}
void NoteEditor::fitHeight() {
    const auto *clip = panel.details();
    const auto area = notesArea();
    if (clip == nullptr || area.getHeight() <= 0)
        return;
    if (keys.isFolded()) {
        keys.keyHeight = std::clamp(area.getHeight() / std::max(1, keys.rowCount()), KeyTracks::kMinHeight, KeyTracks::kMaxHeight);
        keys.scrollY = 0;
        keys.clampScroll(area.getHeight());
        repaint();
        return;
    }
    int low = 60, high = 71;
    bool any = false;
    const auto take = [&](const std::vector<engine::ClipNote> &notes) {
        for (const auto &n : notes) {
            low = any ? std::min<int>(low, n.key) : n.key;
            high = any ? std::max<int>(high, n.key) : n.key;
            any = true;
        }
    };
    take(clip->notes);
    for (const auto &layer : panel.others())
        take(layer.details.notes);
    keys.keyHeight = std::clamp(area.getHeight() / (high - low + 1), KeyTracks::kMinHeight, KeyTracks::kMaxHeight);
    keys.show(low, high, area.getHeight());
    repaint();
}
void NoteEditor::zoomTime(bool in) {
    const auto area = notesArea();
    const auto span = timeSelection();
    const auto at = span ? (span->first + span->second) / 2 : insert_ ? *insert_ : time.tick(area.getWidth() / 2.);
    time.zoomAround(in ? ArrangementGeometry::kTimeZoomStep : 1. / ArrangementGeometry::kTimeZoomStep, at);
    panel.root.arrangement.followPaused = true;
    repaint();
    panel.repaint();
}
void NoteEditor::gridKey(int key) {
    // The arrangement's rule (manual 6.10, 10.2.1), on the editor's own grid.
    auto &grid = time.grid;
    switch (key) {
    case 1:
    case 2: {
        const bool narrower = key == 1;
        if (grid.fixed)
            grid.fixedQuarters = std::clamp(grid.fixedQuarters * (narrower ? .5 : 2.), ArrangementGeometry::kFinestGrid, ArrangementGeometry::kWidestGrid);
        else
            grid.narrow = std::clamp(grid.narrow + (narrower ? 1 : -1), -ArrangementGeometry::kGridNarrowest, ArrangementGeometry::kGridNarrowest);
        break;
    }
    case 3:
        grid.triplet = !grid.triplet;
        break;
    case 4:
        grid.snap = !grid.snap;
        break;
    case 5:
        if (!grid.fixed)
            grid.fixedQuarters = time.plainGridQuarters();
        grid.fixed = !grid.fixed;
        break;
    default:
        return;
    }
    repaint();
    panel.repaint();
    panel.keepSettings();
}
// ---- Time inside the clip (manual 10.7) --------------------------------------------------------
bool NoteEditor::crop() {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return false;
    const auto span = timeSelection();
    const auto window = ClipWindow::of(*clip);
    const auto from = span ? window.toSource(clip->loopEnabled ? span->first : std::max(span->first, window.pos)) :
                      clip->loopEnabled ? clip->loopStartTicks : clip->startMarkerTicks;
    const auto to = span ? window.toSource(span->second) :
                    clip->loopEnabled ? clip->loopStartTicks + loopLengthOf(*clip) : endMarkerOf(*clip);
    if (to <= from) return false;
    auto edit = cropNotes(*clip, from, to, span || clip->loopEnabled);
    if (!edit.refusal.empty()) return commit(std::move(edit));
    cropEnvelopes(edit, controllers::readLanes(panel.root.editStore(), clip->id), from, to);
    // Keep source ticks. Move the leading marker first if the new interval
    // lies beyond the old one, so Start is always before End.
    const auto marker = [&](const char *type, std::int64_t ticks) {
        edit.ops.push_back(note_edits_detail::op(type, {{"id", clip->id}, {"ticks", ticks}}, "Crop Clip"));
    };
    if (from >= endMarkerOf(*clip)) marker("clip.setEndMarker", to);
    if (from != clip->startMarkerTicks) marker("clip.setStartMarker", from);
    if (from < endMarkerOf(*clip) && to != endMarkerOf(*clip)) marker("clip.setEndMarker", to);
    if (span && clip->loopEnabled) {
        auto loop = setClipLoop(*clip, from, to - from);
        if (!loop.refusal.empty()) return panel.commit(std::move(loop));
        for (auto &request : loop.ops) edit.ops.push_back(std::move(request));
    }
    for (auto &request : edit.ops) request.label = "Crop Clip";
    return commit(std::move(edit));
}
bool NoteEditor::timeCommand(TimeCommand command) {
    const auto *clip = panel.details();
    const auto span = timeSelection();
    if (clip == nullptr || !span)
        return false;
    const auto window = ClipWindow::of(*clip);
    const auto from = window.toSource(span->first), to = window.toSource(span->second);
    auto edit = command == TimeCommand::Duplicate ? duplicateTime(*clip, from, to)
              : command == TimeCommand::Delete    ? deleteTime(*clip, from, to)
                                                  : insertTime(*clip, from, to);
    if (edit.refusal.empty()) {
        auto lanes = controllers::readLanes(panel.root.editStore(), clip->id);
        if (command == TimeCommand::Duplicate)
            duplicateTimeEnvelopes(edit, std::move(lanes), from, to);
        else if (command == TimeCommand::Delete)
            deleteTimeEnvelopes(edit, std::move(lanes), from, to);
        else
            insertTimeEnvelopes(edit, std::move(lanes), from, to);
    }
    const bool done = commit(std::move(edit));
    // The deleted time is gone: the insert marker stands where it was.
    if (done && command == TimeCommand::Delete)
        placeMarker(span->first, false);
    return done;
}
bool NoteEditor::duplicateLoop() {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return false;
    const auto start = clip->loopStartTicks, length = loopLengthOf(*clip);
    if (length <= 0)
        return false;
    auto edit = duplicateTime(*clip, start, start + length, "Duplicate Loop");
    if (!edit.refusal.empty())
        return commit(std::move(edit));
    duplicateTimeEnvelopes(edit, controllers::readLanes(panel.root.editStore(), clip->id),
                           start, start + length, "Duplicate Loop");
    if (!edit.refusal.empty())
        return commit(std::move(edit));
    OpRequest loop;
    loop.opType = "clip.setLoop";
    loop.payload = {{"id", clip->id}, {"on", clip->loopEnabled}, {"start", start}, {"length", 2 * length}};
    loop.label = "Duplicate Loop";
    // The loop's op first: the step is named for it even when the loop holds no notes.
    edit.ops.insert(edit.ops.begin(), std::move(loop));
    if (!commit(std::move(edit)))
        return false;
    // Zoomed out as far as needed to show the whole loop.
    const auto window = ClipWindow::of(*clip);
    const auto area = notesArea();
    if (const auto end = window.toArrangement(start + 2 * length); time.x(end) > area.getWidth() || time.x(window.toArrangement(start)) < 0) {
        const auto from = std::min(window.pos, window.toArrangement(start));
        const auto to = std::max(window.end(), end);
        time.fit(from, to + (to - from) / 24, area.getWidth());
        panel.repaint(panel.gridBox());
    }
    repaint();
    return true;
}
// ---- MIDI Note Stretch (manual 10.5.6) ---------------------------------------------------------
std::size_t NoteEditor::selectedNoteCount() const noexcept {
    std::size_t count = selected_.size();
    if (!panel.focus())
        for (const auto &layer : panel.others())
            if (const auto *selection = selectionFor(layer.details.id))
                count += selection->size();
    return count;
}
std::vector<std::uint64_t> NoteEditor::stretchTargets() const {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return {};
    if (selectedNoteCount() >= 2)
        return selected();
    std::vector<std::uint64_t> ids;
    if (const auto span = timeSelection(); span && !anySelected()) {
        const auto window = ClipWindow::of(*clip);
        for (const auto &n : clip->notes)
            if (const auto at = window.toArrangement(n.startTicks); at >= span->first && at < span->second)
                ids.push_back(n.id);
    }
    return ids;
}
std::optional<std::pair<std::int64_t, std::int64_t>> NoteEditor::stretchSpan() const {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return std::nullopt;
    if (drag_ == Drag::Stretch)
        // Held: the pair as the drag has it.
        return stretchPart_ == StretchPart::Start ? std::pair{stretchNow_, stretchB_}
               : stretchPart_ == StretchPart::End ? std::pair{stretchA_, stretchNow_}
                                                  : std::pair{stretchA_, stretchB_};
    if (selectedNoteCount() >= 2)
        return selectedNoteSpan();
    const auto window = ClipWindow::of(*clip);
    if (const auto span = timeSelection(); span && !anySelected())
        for (const auto &n : clip->notes)
            if (const auto at = window.toArrangement(n.startTicks); at >= span->first && at < span->second)
                return span;
    return std::nullopt;
}
NoteEditor::StretchPart NoteEditor::stretchPartAt(juce::Point<int> at) const {
    const auto area = stretchArea();
    if (!area.contains(at))
        return StretchPart::None;
    const auto span = stretchSpan();
    if (!span)
        return StretchPart::None;
    const int a = area.getX() + static_cast<int>(std::clamp(time.x(span->first), -1e6, 1e6));
    const int b = area.getX() + static_cast<int>(std::clamp(time.x(span->second), -1e6, 1e6));
    const int toA = std::abs(at.x - a), toB = std::abs(at.x - b);
    if (std::min(toA, toB) <= 5)
        return toB < toA ? StretchPart::End : StretchPart::Start;
    return at.x > a && at.x < b && span->second - span->first >= 2 ? StretchPart::Middle : StretchPart::None;
}
std::int64_t NoteEditor::stretchMap(std::int64_t songTick) const noexcept {
    switch (stretchPart_) {
    case StretchPart::Start:
        return stretchPoint(songTick, stretchA_, stretchB_, stretchNow_, stretchB_);
    case StretchPart::End:
        return stretchPoint(songTick, stretchA_, stretchB_, stretchA_, stretchNow_);
    case StretchPart::Middle:
        return stretchPointAround(songTick, stretchA_, stretchP_, stretchB_, stretchNow_);
    case StretchPart::None:
        break;
    }
    return songTick;
}
// ---- The editor's context menu -----------------------------------------------------------------
std::string NoteEditor::named(int key) const {
    if (const auto it = drumNames_.find(key); it != drumNames_.end() && !it->second.empty())
        return it->second;
    const int k = std::clamp(key, 0, kNoteKeys - 1);
    if (spelling == NoteSpelling::Numbers)
        return std::to_string(k);
    const auto &settings = panel.root.commandSettings();
    const auto middleC = settings.get("music.middleC");
    const int octaveOffset = middleC.is_string() && middleC.get<std::string>() == "C4" ? -1 : -2;
    const auto naming = settings.get("music.pitchNaming");
    const std::string scheme = naming.is_string() ? naming.get<std::string>() : std::string{};
    static const char *const kEnglishSharps[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    static const char *const kEnglishFlats[12] = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};
    static const char *const kGermanSharps[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "H"};
    static const char *const kGermanFlats[12] = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "B", "H"};
    static const char *const kSolfegeSharps[12] = {"Do", "Do#", "Re", "Re#", "Mi", "Fa", "Fa#", "Sol", "Sol#", "La", "La#", "Si"};
    static const char *const kSolfegeFlats[12] = {"Do", "Reb", "Re", "Mib", "Mi", "Fa", "Solb", "Sol", "Lab", "La", "Sib", "Si"};
    const char *const *sharps = kEnglishSharps;
    const char *const *flats = kEnglishFlats;
    if (scheme == "german") {
        sharps = kGermanSharps;
        flats = kGermanFlats;
    } else if (scheme == "solfege") {
        sharps = kSolfegeSharps;
        flats = kSolfegeFlats;
    }
    const int pc = k % 12;
    const std::string sharp = sharps[pc], flat = flats[pc], octave = std::to_string(k / 12 + octaveOffset);
    if (sharp == flat)
        return sharp + octave;
    const auto *clip = panel.details();
    const int scaleRoot = clip != nullptr ? static_cast<int>(clip->scale.root) : 0;
    switch (spelling) {
    case NoteSpelling::Flats:
        return flat + octave;
    case NoteSpelling::Both:
        return sharp + "/" + flat + octave;
    case NoteSpelling::Auto:
        return (flatSide(scaleRoot) ? flat : sharp) + octave;
    default:
        return sharp + octave;
    }
}
juce::PopupMenu NoteEditor::spellingMenu() const {
    juce::PopupMenu menu;
    static constexpr const char *kNames[] = {"Sharps (C#)", "Flats (Db)", "Sharps and Flats (C#/Db)", "Auto", "MIDI Note Numbers"};
    for (int i = 0; i < 5; ++i) {
        if (i == 4)
            menu.addSeparator();
        menu.addItem(i + 1, kNames[i], true, static_cast<int>(spelling) == i);
    }
    return menu;
}
bool NoteEditor::chooseSpelling(int item) {
    if (item < 1 || item > 5)
        return false;
    spelling = static_cast<NoteSpelling>(item - 1);
    repaint();
    panel.repaint();
    panel.keepSettings();
    panel.root.mark(DirtySet::Status);
    return true;
}
bool NoteEditor::hasContext() const { return contextOverride.value_or(isShowing() && hasKeyboardFocus(true)); }
void NoteEditor::contextClick(juce::Point<int> at) {
    laneMenu_ = at.x < kKeysWidth && at.y >= notesArea().getBottom() && at.y < getHeight() &&
                (velocityArea().isEmpty() != chanceArea().isEmpty());
    if (const auto *n = noteAt(at); n != nullptr && !isSelected(n->id)) {
        selected_.set({n->id});
        otherSelected_.clear();
        head_.reset();
    }
    repaint();
}
NoteEditor::ContextEntry NoteEditor::contextEntry(int item) const {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return {{}, false, false};
    const bool notes = anySelected(), timed = timeSelection().has_value();
    // SC-233: with time selected and no note, Cut, Copy and Delete act on the notes that begin in it,
    // and Duplicate on the time.
    const bool timedNotes = !notes && timed && !notesInTime().empty();
    switch (item) {
    case kCut:
        return {"Cut", notes || timedNotes};
    case kCopy:
        return {"Copy", notes || timedNotes};
    case kPaste:
        return {"Paste", hasNoteCopy()};
    case kDuplicate:
        return {"Duplicate", notes || (!notes && timed)};
    case kDelete:
        return {"Delete", notes || timedNotes};
    case kDeactivate: {
        bool allOff = notes;
        for (const auto &n : clip->notes)
            if (isSelected(n.id) && n.active)
                allOff = false;
        return {allOff ? "Activate Note(s)" : "Deactivate Note(s)", notes};
    }
    case kSelectAll:
        return {"Select All"};
    case kInvertSelection:
        return {"Invert Selection", !clip->notes.empty()};
    case kQuantize:
        return {"Quantize", !clip->notes.empty() || anySelected()};
    case kQuantizeSettings:
        return {"Quantize Settings..."};
    case kSplit:
        return {notes ? "Chop Notes on Grid" : timed ? "Split Notes at Time Selection" : "Split Notes at Insert Marker",
                notes || timed || insert_.has_value()};
    case kPlayAll:
    case kPlayOne:
        return {item == kPlayOne ? "Group Notes (Play One)" : "Group Notes (Play All)",
                clip->variationsAvailable && selected_.size() >= 2};
    case kUngroupNotes:
        return {"Ungroup Notes", clip->variationsAvailable && std::any_of(clip->notes.begin(), clip->notes.end(),
            [this](const auto& n){ return isSelected(n.id) && n.variation.group != 0; })};
    case kJoin:
        return {"Join Notes", notes};
    case kFitToRange:
        return {"Fit to Time Range", canFitToRange()};
    case kCrop:
        return {timed ? "Crop Clip to Time Selection" : "Crop Clip"};
    case kDuplicateTime:
        return {"Duplicate Time", timed};
    case kDeleteTime:
        return {"Delete Time", timed};
    case kInsertTime:
        return {"Insert Time", timed};
    case kDuplicateLoop:
        return {"Duplicate Loop", loopLengthOf(*clip) > 0};
    case kFoldToNotes:
        return {"Fold to Notes", true, folded_};
    case kFoldToScale:
        return {"Fold to Scale", scaleOn(), scaleOn() && scaleFolded_};
    case kHighlightScale:
        return {"Highlight Scales", scaleOn(), scaleOn() && highlightScale};
    default:
        return {{}, false, false};
    }
}
juce::PopupMenu NoteEditor::contextMenu() const {
    juce::PopupMenu menu;
    if (panel.details() == nullptr)
        return menu;
    if (laneMenu_) {
        menu.addItem(kSwapLane, "Swap Lane");
        return menu;
    }
    // 0 is a separator; -1 the Grid submenu.
    static constexpr int kItems[] = {kCut, kCopy, kPaste, kDuplicate, kDelete, 0, kDeactivate, 0, kSelectAll, kInvertSelection, 0,
                                     kQuantize, kQuantizeSettings, kSplit, kJoin, kFitToRange, 0, kPlayAll, kPlayOne, kUngroupNotes, 0, kCrop, kDuplicateTime, kDeleteTime, kInsertTime,
                                     kDuplicateLoop, 0, -1, kFoldToNotes, kFoldToScale, kHighlightScale};
    for (const int item : kItems) {
        if (item >= kPlayAll && item <= kUngroupNotes && !panel.details()->variationsAvailable) continue;
        if (item == 0) {
            menu.addSeparator();
        } else if (item < 0) {
            menu.addSubMenu("Grid", panel.gridMenu(kGridItems));
        } else {
            const auto entry = contextEntry(item);
            menu.addItem(item, entry.text, entry.enabled, entry.ticked);
        }
    }
    return menu;
}
bool NoteEditor::chooseContextItem(int item) {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return false;
    switch (item) {
    case kSwapLane:
        laneMenu_ = false;
        showNoteLanes(!chanceArea().isEmpty(),chanceArea().isEmpty());
        return true;
    case kCut:
        return cutSelected();
    case kCopy:
        return copySelected();
    case kPaste:
        return paste();
    case kDuplicate:
        return duplicate();
    case kDelete:
        return deleteSelectedNotes();
    case kDeactivate:
        return deactivateSelectedNotes();
    case kSelectAll:
        selectAllNotes();
        return true;
    case kInvertSelection:
        invertSelection();
        return true;
    case kQuantize:
        return quantize();
    case kQuantizeSettings:
        return panel.showQuantizeSettings();
    case kSplit:
        return splitOrChop();
    case kPlayAll:
    case kPlayOne:
    case kUngroupNotes:
        return groupNotes(item);
    case kJoin:
        return join();
    case kFitToRange:
        return fitToRange();
    case kCrop:
        return crop();
    case kDuplicateTime:
        return timeCommand(TimeCommand::Duplicate);
    case kDeleteTime:
        return timeCommand(TimeCommand::Delete);
    case kInsertTime:
        return timeCommand(TimeCommand::Insert);
    case kDuplicateLoop:
        return duplicateLoop();
    case kFoldToNotes:
        setFold(!folded_);
        panel.repaint();
        return true;
    case kFoldToScale:
        if (!scaleOn())
            return false;
        setScaleFold(!scaleFolded_);
        panel.repaint();
        return true;
    case kHighlightScale:
        if (!scaleOn())
            return false;
        highlightScale = !highlightScale;
        repaint();
        panel.repaint();
        panel.keepSettings();
        return true;
    default:
        return item >= kGridItems && panel.chooseGrid(item - kGridItems);
    }
}
bool NoteEditor::deleteSelectedNotes() {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return false;
    if (anySelected()) {
        commit(across([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) { return deleteNotes(of, ids); }));
        return true;
    }
    if (const auto timed = notesInTime(); !timed.empty()) {
        commit(deleteNotes(*clip, timed)); // SC-233: the notes that begin in the time selected
        return true;
    }
    return false;
}
bool NoteEditor::deactivateSelectedNotes() {
    if (panel.details() == nullptr || !anySelected())
        return false;
    commit(across([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) { return toggleNotesActive(of, ids); }));
    return true;
}
void NoteEditor::selectAllNotes() {
    const auto *clip = panel.details();
    if (clip == nullptr)
        return;
    const auto selectAll = [](Selection &selection, const engine::ClipDetails &of) {
        std::vector<std::uint64_t> ids;
        ids.reserve(of.notes.size());
        for (const auto &n : of.notes)
            ids.push_back(n.id);
        selection.set(std::move(ids));
    };
    selectAll(selected_, *clip);
    // With several clips shown and Focus off, every clip's notes.
    otherSelected_.clear();
    if (!panel.focus())
        for (const auto &layer : panel.others())
            if (!layer.details.notes.empty())
                selectAll(otherSelection(layer.details.id), layer.details);
    repaint();
}
bool NoteEditor::isSelected(std::uint64_t id) const noexcept {
    return selected_.contains(id);
}
void NoteEditor::select(std::vector<std::uint64_t> ids) {
    if (ids != selected_.ids() && !panel.finishTool()) return;
    typedVelocity_.clear();
    if (ids.empty())
        otherSelected_.clear();
    selected_.set(std::move(ids));
    updateCursor();
    repaint();
}
void NoteEditor::prune() {
    selected_.prune(panel.details());
    // The other clips' selected notes go with their notes and their clips.
    for (auto &entry : otherSelected_) {
        const engine::ClipDetails *of = nullptr;
        for (const auto &layer : panel.others())
            if (layer.details.id == entry.first)
                of = &layer.details;
        entry.second.prune(of);
    }
    std::erase_if(otherSelected_, [](const auto &entry) { return entry.second.empty(); });
    if (scaleFolded_ && !scaleOn())
        scaleFolded_ = false;
    // Manual 10.6. Outside Fold to Notes, show the keys with occupied pads.
    drumNames_.clear();
    if (const auto *clip = panel.details()) {
        if (const auto *track = panel.root.reader().findTrack(clip->trackId)) {
            for (const auto &chain : track->rackChains) {
                if (!chain.drum || chain.drum->isReturn || !chain.hasDevices) continue;
                const auto add = [&](int key) {
                    auto [it, inserted] = drumNames_.try_emplace(key, chain.name);
                    if (!inserted) it->second = "Multi";
                };
                if (chain.drum->receive)
                    add(static_cast<int>(*chain.drum->receive));
                else
                    for (int key = 0; key < kNoteKeys; ++key) add(key);
            }
        }
    }
    if (folded_ || scaleFolded_ || keys.isFolded() || !drumNames_.empty())
        refold();
    updateTimeBounds();
    updateCursor();
}
std::int64_t NoteEditor::gridTicks() const noexcept {
    return std::max<std::int64_t>(1, static_cast<std::int64_t>(time.gridQuarters() * static_cast<double>(textproj::kPPQ)));
}
bool NoteEditor::snapping(const juce::ModifierKeys &mods) const noexcept {
    // Alt (Cmd on the Mac) bypasses snapping; with the grid off, it snaps while held (manual 10.2.1).
    return time.grid.snap != alternateNoteGesture(mods);
}
const engine::ClipNote *NoteEditor::noteAt(juce::Point<int> at, NotePart *part) const noexcept {
    const auto *clip = panel.details();
    if (clip == nullptr || !notesArea().contains(at))
        return nullptr;
    for (auto it = clip->notes.rbegin(); it != clip->notes.rend(); ++it)
        if (const auto box = boxOf(*it))
            if (const auto p = notePart(*box, at.x, at.y); p != NotePart::None) {
                if (part != nullptr)
                    *part = p;
                return &*it;
            }
    return nullptr;
}
engine::ClipNote NoteEditor::shown(const engine::ClipNote &note) const noexcept {
    auto out = note;
    if (drag_ == Drag::Stretch) {
        if (!stretchNotes_.contains(note.id))
            return out;
        if (const auto *clip = panel.details()) {
            const auto window = ClipWindow::of(*clip);
            const auto a = window.toSource(stretchMap(window.toArrangement(note.startTicks)));
            const auto b = window.toSource(stretchMap(window.toArrangement(note.startTicks + note.durationTicks)));
            out.startTicks = std::min(a, b);
            out.durationTicks = std::max(kShortestNote, std::abs(b - a));
        }
        return out;
    }
    if (drag_ == Drag::Trim) {
        for (const auto &[id, length] : trimPreview_)
            if (id == note.id)
                out.durationTicks = length;
        return out;
    }
    if (drag_ == Drag::Chance || drag_ == Drag::Deviation) {
        for (const auto& [id, value] : shapePreview_)
            if (id == note.id) {
                if (drag_ == Drag::Chance) out.probability = static_cast<std::uint16_t>(value);
                else out.variation.deviation = value;
            }
        return out;
    }
    if (drag_ == Drag::Shape || drag_ == Drag::Handle || drag_ == Drag::Velocity || drag_ == Drag::LaneDraw) {
        for (const auto &[id, value] : shapePreview_)
            if (id == note.id)
                out.velocity = static_cast<std::uint8_t>(value);
        return out;
    }
    if (drag_ == Drag::None || drag_ == Drag::Band || !isSelected(note.id))
        return out;
    return dragged(note);
}
engine::ClipNote NoteEditor::shownIn(const engine::ClipNote &note, std::int64_t clip) const noexcept {
    if (panel.focus())
        return note;
    if (drag_ == Drag::Stretch) {
        const auto found = stretchOtherNotes_.find(clip);
        if (found == stretchOtherNotes_.end() || !found->second.contains(note.id))
            return note;
        for (const auto &layer : panel.others())
            if (layer.details.id == clip) {
                auto out = note;
                const auto window = ClipWindow::of(layer.details);
                const auto a = window.toSource(stretchMap(window.toArrangement(note.startTicks)));
                const auto b = window.toSource(stretchMap(window.toArrangement(note.startTicks + note.durationTicks)));
                out.startTicks = std::min(a, b);
                out.durationTicks = std::max(kShortestNote, std::abs(b - a));
                return out;
            }
        return note;
    }
    if (drag_ == Drag::Velocity || drag_ == Drag::LaneDraw || drag_ == Drag::Chance) {
        if (const auto found = otherShapePreview_.find(clip); found != otherShapePreview_.end())
            for (const auto &[id, value] : found->second)
                if (id == note.id) {
                    auto out = note;
                    if (drag_ == Drag::Chance)
                        out.probability = static_cast<std::uint16_t>(value);
                    else
                        out.velocity = static_cast<std::uint8_t>(value);
                    return out;
                }
        return note;
    }
    const auto *selection = selectionFor(clip);
    const bool moving = drag_ == Drag::Move || drag_ == Drag::Start || drag_ == Drag::End;
    if (!moving || !selection || !selection->contains(note.id))
        return note;
    return dragged(note);
}
int NoteEditor::clampedRowDelta(int rowDelta) const noexcept {
    if (!keys.isFolded() || rowDelta == 0)
        return 0;
    int minRow = keys.rowCount(), maxRow = -1;
    const auto widen = [&](const engine::ClipDetails &of) {
        const auto *selection = selectionFor(of.id);
        if (!selection || selection->empty())
            return;
        for (const auto &n : of.notes)
            if (selection->contains(n.id))
                if (const auto row = keys.rowOf(n.key)) {
                    minRow = std::min(minRow, *row);
                    maxRow = std::max(maxRow, *row);
                }
    };
    if (const auto *clip = panel.details())
        widen(*clip);
    if (!panel.focus())
        for (const auto &layer : panel.others())
            widen(layer.details);
    if (minRow > maxRow)
        return 0;
    return std::clamp(rowDelta, -minRow, keys.rowCount() - 1 - maxRow);
}
int NoteEditor::steppedKey(int key, int rowDelta) const noexcept {
    if (rowDelta == 0)
        return key;
    if (const auto row = keys.rowOf(key))
        if (const auto next = keys.keyOfRow(*row + rowDelta))
            return *next;
    return key;
}
engine::ClipNote NoteEditor::dragged(const engine::ClipNote &note) const noexcept {
    auto out = note;
    if (drag_ == Drag::Move) {
        out.startTicks += dragTicks_;
        out.key = static_cast<std::uint8_t>(keys.isFolded()
                                                ? steppedKey(note.key, dragRows_)
                                                : std::clamp(static_cast<int>(note.key) + dragKeys_, 0, kNoteKeys - 1));
    } else if (drag_ == Drag::Start) {
        const auto by = std::min(dragTicks_, std::max<std::int64_t>(0, note.durationTicks - kShortestNote));
        out.startTicks += by;
        out.durationTicks -= by;
    } else if (drag_ == Drag::End) {
        out.durationTicks = std::max(kShortestNote, note.durationTicks + dragTicks_);
    }
    return out;
}
bool NoteEditor::commit(NoteEdit edit) {
    repaint();
    if (!edit.refusal.empty()) {
        panel.root.say(std::move(edit.refusal));
        return false;
    }
    if (edit.ops.empty())
        return true;
    // Live's overlap rule: a note placed over another on its key survives; the older is cut or removed.
    if (const auto *clip = panel.details())
        edit = withOverlaps(*clip, std::move(edit));
    for (const auto &layer : panel.others())
        edit = withOverlaps(layer.details, std::move(edit));
    if (!edit.refusal.empty()) {
        panel.root.say(std::move(edit.refusal));
        return false;
    }
    // One batch, one undo step; the clip is read again at once, so the next event sees it.
    if (!panel.root.submitEdits(std::move(edit.ops)))
        return false;
    if (!edit.select.empty() || !selected_.empty())
        selected_.set(std::move(edit.select));
    panel.reread();
    return true;
}
bool NoteEditor::commit(MultiEdit multi) {
    if (!commit(std::move(multi.edit)))
        return false;
    if (!multi.otherSelect.empty()) {
        for (auto &entry : multi.otherSelect) {
            if (entry.second.empty())
                otherSelected_.erase(entry.first);
            else
                otherSelection(entry.first).set(std::move(entry.second));
        }
        prune();
        repaint();
    }
    return true;
}
bool NoteEditor::scrubGestureAt(juce::Point<int> at, const juce::ModifierKeys &mods) const {
    const bool inStrip = scrubArea().contains(at);
    const bool shifted = mods.isShiftDown();
    if (!inStrip && !(shifted && rulerArea().contains(at)))
        return false;
    const bool permanent = panel.root.commandSettings().get("lookfeel.permanentScrubAreas") == true;
    return permanent ? inStrip : shifted;
}
juce::MouseCursor::StandardCursorType NoteEditor::cursorAt(juce::Point<int> at, const juce::ModifierKeys &mods) const {
    using Cursor = juce::MouseCursor;
    if (panel.details() == nullptr)
        return Cursor::NormalCursor;
    if (scrubGestureAt(at, mods))
        return Cursor::PointingHandCursor;
    const auto rulerPart = rulerPartAt(at);
    if (rulerPart != RulerPart::None)
        return rulerPart == RulerPart::Loop ? Cursor::DraggingHandCursor : Cursor::LeftRightResizeCursor;
    if (keysArea().contains(at))
        return Cursor::NormalCursor; // piano keys take priority over the lane divider
    if (laneDivider().contains(at) || (!velocityArea().isEmpty() && !chanceArea().isEmpty() && std::abs(at.y-chanceArea().getY()) < 3))
        return noteAt(at) == nullptr && otherClipAt(at) != 0 ? Cursor::NormalCursor : Cursor::UpDownResizeCursor;
    if (stretchPartAt(at) != StretchPart::None)
        return Cursor::LeftRightResizeCursor;
    if (velocityArea().contains(at) && drawMode_ && shape_ == LaneShape::Pointer)
        return Cursor::CrosshairCursor;
    if (!notesArea().contains(at))
        return Cursor::NormalCursor;

    NotePart part = NotePart::None;
    const auto *note = noteAt(at, &part);
    if (drawMode_ || trimMode_) {
        if (note == nullptr && otherClipAt(at) != 0)
            return Cursor::NormalCursor;
        return trimMode_ || note != nullptr || keys.keyAt(at.y - notesArea().getY())
                   ? Cursor::CrosshairCursor : Cursor::NormalCursor;
    }
    if (note == nullptr || (mods.isShiftDown() ? isSelected(note->id) : alternateNoteGesture(mods)))
        return Cursor::NormalCursor;
    return part == NotePart::Start || part == NotePart::End ? Cursor::LeftRightResizeCursor : Cursor::NormalCursor;
}
void NoteEditor::updateCursor() {
    if (drag_ == Drag::None)
        setMouseCursor(hover_ ? cursorAt(*hover_, hoverMods_) : juce::MouseCursor::NormalCursor);
}
void NoteEditor::mouseEnter(const juce::MouseEvent &e) { mouseMove(e); }
void NoteEditor::mouseMove(const juce::MouseEvent &e) {
    const auto at = e.getPosition();
    hover_ = getLocalBounds().contains(at) ? std::optional{at} : std::nullopt;
    hoverMods_ = e.mods;
    if (chanceLane_ || (panel.details() && panel.details()->variationsAvailable)) repaint();
    updateCursor();
}
void NoteEditor::mouseExit(const juce::MouseEvent &) {
    hover_.reset();
    repaint();
    updateCursor();
}
void NoteEditor::modifierKeysChanged(const juce::ModifierKeys &mods) {
    hoverMods_ = mods;
    updateCursor();
    juce::Component::modifierKeysChanged(mods);
}
void NoteEditor::mouseDown(const juce::MouseEvent &e) {
    if (!panel.finishTool()) return;
    focusIfShowing(*this);
    releasePianoPreview();
    cancelRulerDrag();
    drag_ = Drag::None;
    pastSlop_ = false;
    mouseMove(e);
    copying_ = false;
    dragTicks_ = 0;
    dragKeys_ = 0;
    dragRows_ = 0;
    typedVelocity_.clear();
    from_ = to_ = e.getPosition();
    chanceFocus_ = chanceArea().contains(from_);
    laneMenu_ = false;
    const auto area = notesArea();
    dragLeft_ = time.left;
    dragScale_ = time.scale;
    dragScrollY_ = keys.scrollY;
    dragStartTick_ = time.tick(static_cast<double>(from_.x - area.getX()));
    dragStartKey_ = keys.keyAt(from_.y - area.getY());
    dragAutoRepeat_ = false;
    const auto *clip = panel.details();
    if (clip != nullptr && e.mods.isPopupMenu()) {
        if (const auto* marker = markerAt(from_,true)) {
            selected_.set({marker->id});
            std::vector<std::uint64_t> ids;
            for (const auto* member : chanceTargets()) ids.push_back(member->id);
            selected_.set(std::move(ids));
        }
        if (keysArea().contains(from_)) {
            // The piano ruler's own menu: how the notes are spelled.
            juce::Component::SafePointer<NoteEditor> piano(this);
            spellingMenu().showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [piano](int item) {
                if (piano != nullptr && item > 0)
                    piano->chooseSpelling(item);
            });
            return;
        }
        // A right-click: a note under it that is not selected is selected first; then the menu.
        contextClick(from_);
        juce::Component::SafePointer<NoteEditor> safe(this);
        contextMenu().showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe](int item) {
            if (safe != nullptr && item > 0)
                safe->chooseContextItem(item);
        });
        return;
    }
    if (clip == nullptr)
        return;
    if (scrubGestureAt(from_, e.mods)) {
        // As in Arrangement, launch quantization is applied once the transport owns it.
        if (panel.root.playFrom(std::max<std::int64_t>(0, time.tick(static_cast<double>(e.position.x) - scrubArea().getX()))))
            panel.root.arrangement.followPaused = false;
        return;
    }
    if (scrubArea().contains(from_))
        return;
    if (picked_ != RulerPart::None && area.contains(from_) && e.mods.isCommandDown() && !e.mods.isAltDown()) {
        // The command key moves the selected region's markers here, including on macOS.
        const auto songTick = time.grid.snap ? time.snap(dragStartTick_, false) : dragStartTick_;
        panel.setField(e.mods.isShiftDown() ? ClipViewPanel::Field::End : ClipViewPanel::Field::Start,
                       ClipWindow::of(*clip).toSource(songTick));
        return;
    }
    if (std::uint64_t picked = 0; noteAt(from_) == nullptr) {
        if (const auto other = otherClipAt(from_, &picked); other != 0 && picked != 0 && e.mods.isShiftDown() && !panel.focus()) {
            auto &selection = otherSelection(other);
            if (selection.contains(picked))
                selection.erase(picked);
            else {
                selection.add(picked);
                for (const auto &layer : panel.others())
                    if (layer.details.id == other)
                        if (const auto *note = note_edits_detail::find(layer.details, picked))
                            audition(layer.details.trackId, note->key, note->velocity);
            }
            repaint();
            return;
        } else if (other != 0) {
            // Another clip's loop bar or note: that clip becomes the one being edited (manual 10.8).
            if (panel.activate(other) && picked != 0) {
                selected_.set({picked});
                otherSelected_.clear();
                auditionSelected();
            }
            repaint();
            return;
        }
    }
    if (!e.mods.isShiftDown())
        panel.clearFilters(); // a plain click in the editor lets every applied filter go (manual 10.5.3)
    if (const auto part = rulerPartAt(from_); part != RulerPart::None) {
        // A ruler handle: it is selected, for the arrows, and a drag begins.
        selected_.clear();
        otherSelected_.clear();
        head_.reset();
        priorPicked_ = picked_;
        picked_ = part == RulerPart::LoopStart || part == RulerPart::LoopEnd ? RulerPart::Loop : part;
        rulerDrag_ = part;
        rulerClip_ = clip->id;
        rulerGeneration_ = panel.root.committedGeneration();
        loopPreview_.reset();
        markerPreview_.reset();
        drag_ = Drag::Ruler;
        panel.root.refreshHistoryControls();
        repaint();
        return;
    }
    picked_ = RulerPart::None; // anything else pressed lets the brace or the marker go
    if (rulerArea().contains(from_)) {
        // The time ruler, as the arrangement's: a drag scrolls sideways and zooms up and down.
        viewLast_ = from_;
        drag_ = Drag::Zoom;
        return;
    }
    if (const auto piano = keysArea(); piano.contains(from_)) {
        // A piano key selects its key track's notes; with Shift it adds them, or takes them out
        // when all of them are in (manual 10.5.2).
        if (const auto key = keys.keyAt(from_.y - piano.getY())) {
            audition(clip->trackId, *key, 100, true);
            std::vector<std::uint64_t> track;
            for (const auto &n : clip->notes)
                if (n.key == *key)
                    track.push_back(n.id);
            if (!e.mods.isShiftDown()) {
                otherSelected_.clear();
                selected_.set(std::move(track));
            } else {
                const bool all = !track.empty() && std::all_of(track.begin(), track.end(), [this](std::uint64_t id) { return isSelected(id); });
                if (all)
                    selected_.erase(track);
                else
                    for (const auto id : track)
                        selected_.add(id);
            }
            head_.reset();
        }
        viewLast_ = from_;
        zoomFrom_ = from_.x;
        drag_ = Drag::Keys;
        repaint();
        return;
    }
    if (shapeBox().contains(from_)) {
        juce::Component::SafePointer<NoteEditor> safe(this);
        shapeMenu().showMenuAsync(
            juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(shapeBox())),
            [safe](int item) {
                if (safe != nullptr && item > 0)
                    safe->chooseShape(item);
            });
        return;
    }
    if (laneDivider().contains(from_)) {
        laneFrom_ = velocityArea().isEmpty() ? chanceArea().getHeight() : velocityArea().getHeight();
        drag_ = Drag::LaneSize;
        return;
    }
    if (!velocityArea().isEmpty() && !chanceArea().isEmpty() && std::abs(from_.y-chanceArea().getY()) < 3) {
        laneFrom_ = chanceArea().getHeight();
        drag_ = Drag::ChanceSize;
        return;
    }
    if (chanceFocus_) {
        if (const auto* marker = markerAt(from_,true)) {
            const bool remove = isSelected(marker->id) && e.mods.isShiftDown();
            if (!isSelected(marker->id) && !e.mods.isShiftDown()) {
                selected_.clear();
                otherSelected_.clear();
            }
            for (const auto& n : clip->notes)
                if (n.id == marker->id || (marker->variation.group && marker->variation.group == n.variation.group)) {
                    if (remove) selected_.erase(n.id);
                    else selected_.add(n.id);
                }
            if (!remove) {
                anchor_ = marker->id;
                drag_ = Drag::Chance;
                shapePreview_.clear();
                otherShapePreview_.clear();
            }
        }
        repaint();
        return;
    }
    if (const auto lane = velocityArea(); lane.contains(from_)) {
        if (shape_ != LaneShape::Pointer && from_.x >= lane.getX()) {
            // A line tool's stroke begins.
            shapePreview_.clear();
            drag_ = Drag::Shape;
            shapeStroke();
            repaint();
            return;
        }
        if (drawMode_ && from_.x >= lane.getX()) {
            // Draw Mode in the lane (manual 10.5.12.1): the stroke sets the velocities it crosses.
            shapePreview_.clear();
            otherShapePreview_.clear();
            laneLast_ = from_;
            drag_ = Drag::LaneDraw;
            laneDrawStroke(e.mods);
            repaint();
            return;
        }
        if (e.mods.isCommandDown() && clip->variationsAvailable) {
            if (const auto* marker = markerAt(from_,false)) {
                if (!isSelected(marker->id)) {
                    selected_.set({marker->id});
                    otherSelected_.clear();
                }
                anchor_ = marker->id;
                drag_ = Drag::Deviation;
                shapePreview_.clear();
                repaint();
                return;
            }
        }
        if (const auto handle = handleAt(from_); handle != LaneHandle::None) {
            handle_ = handle;
            drag_ = Drag::Handle;
            handleDrag();
            repaint();
            return;
        }
        // The marker nearest the pointer, breaking chord ties by vertical height and selection.
        const auto *best = markerAt(from_, false);
        if (best != nullptr && e.mods.isShiftDown()) {
            // Shift adds the marker to the selection, or takes it out (manual 10.5.12).
            if (isSelected(best->id))
                selected_.erase(best->id);
            else
                selected_.add(best->id);
        } else if (best != nullptr) {
            if (!isSelected(best->id)) {
                selected_.set({best->id});
                otherSelected_.clear();
            }
            anchor_ = best->id;
            beginVelocityDrag(false);
        }
        repaint();
        return;
    }
    if (const auto part = stretchPartAt(from_); part != StretchPart::None) {
        const auto span = *stretchSpan();
        stretchNotes_.set(stretchTargets());
        stretchOtherNotes_.clear();
        if (selectedNoteCount() >= 2 && !panel.focus())
            for (const auto &layer : panel.others())
                if (const auto *selection = selectionFor(layer.details.id); selection != nullptr && !selection->empty())
                    stretchOtherNotes_[layer.details.id].set(selection->ids());
        stretchA_ = span.first;
        stretchB_ = span.second;
        // The place grabbed between the two, on the nearest grid line unless snapping is bypassed.
        auto grabbed = time.tick(static_cast<double>(from_.x - notesArea().getX()));
        if (snapping(e.mods)) {
            const auto below = time.snap(grabbed, false), above = time.snap(grabbed, true);
            grabbed = grabbed - below <= above - grabbed ? below : above;
        }
        stretchP_ = span.second - span.first >= 2 ? std::clamp(grabbed, span.first + 1, span.second - 1) : span.first;
        stretchNow_ = part == StretchPart::Start ? span.first : part == StretchPart::End ? span.second : stretchP_;
        stretchPart_ = part;
        drag_ = Drag::Stretch;
        repaint();
        return;
    }
    if (trimMode_ && notesArea().contains(from_)) {
        drag_ = Drag::Trim;
        trimStroke(e.mods);
        repaint();
        return;
    }
    if (drawMode_ && notesArea().contains(from_)) {
        // On a note, it deletes it; on empty space, a stroke begins on that key.
        if (const auto *n = noteAt(from_)) {
            commit(deleteNotes(*clip, {n->id}));
        } else if (const auto key = keys.keyAt(from_.y - notesArea().getY())) {
            drawKey_ = *key;
            // Pitch Lock (Display & Input) keeps the stroke on this key; Alt draws the other way.
            lockedStroke_ = (panel.root.commandSettings().get("editing.drawPitchLock") == true) != e.mods.isAltDown();
            melody_.clear();
            selected_.clear();
            otherSelected_.clear();
            drag_ = Drag::Draw;
            audition(clip->trackId, drawKey_);
            if (!lockedStroke_) {
                melody_[time.snap(dragStartTick_, false)] = drawKey_;
                lastStep_ = time.snap(dragStartTick_, false);
            }
        }
        repaint();
        return;
    }
    NotePart part = NotePart::None;
    if (const auto *n = noteAt(from_, &part)) {
        // A click selects the note; Shift adds it to the selection or takes it out (manual 10.5.2).
        head_.reset();
        if (e.mods.isShiftDown()) {
            if (isSelected(n->id))
                selected_.erase(n->id);
            else
                selected_.add(n->id);
        } else if (!isSelected(n->id)) {
            selected_.set({n->id});
            otherSelected_.clear();
        }
        if (isSelected(n->id)) {
            audition(clip->trackId, n->key, n->velocity);
            anchor_ = n->id;
            drag_ = part == NotePart::Start ? Drag::Start : part == NotePart::End ? Drag::End : Drag::Move;
            // Alt (Cmd on the Mac) held at the press: a vertical drag changes velocity (manual 10.5.12).
            if (alternateNoteGesture(e.mods) && !e.mods.isShiftDown())
                beginVelocityDrag(true);
        }
    } else if (notesArea().contains(from_)) {
        if (!e.mods.isShiftDown()) {
            selected_.clear();
            otherSelected_.clear();
            // The insert marker goes where the click is, on the grid (manual 10.5.2).
            const auto at = time.tick(static_cast<double>(from_.x - notesArea().getX()));
            insert_ = snapping(e.mods) ? time.snap(at, false) : at;
            if constexpr (kNoteEditorClickMovesArrangementInsertMarker) {
                panel.root.arrangement.geometry.selection.insert = std::max<std::int64_t>(0, *insert_);
                panel.root.publishSelection();
                panel.root.arrangement.changed();
            }
            head_.reset();
        }
        bandBase_ = selected();
        otherBandBase_ = otherSelected_;
        drag_ = Drag::Band;
    }
    repaint();
}
double NoteEditor::dragAnchorX() const noexcept {
    const int origin = notesArea().getX();
    return origin + (dragLeft_ - time.left) * time.scale + (from_.x - origin) * (time.scale / dragScale_);
}
juce::Point<int> NoteEditor::dragAnchorPoint() const noexcept {
    return {static_cast<int>(std::lround(std::clamp(dragAnchorX(), -1e6, 1e6))),
            from_.y + dragScrollY_ - keys.scrollY};
}
double NoteEditor::dragDistanceTicks() const noexcept {
    return (static_cast<double>(to_.x) - dragAnchorX()) / time.scale * textproj::kPPQ;
}
void NoteEditor::scrollDrag(juce::Rectangle<int> area) {
    const bool vertical = drag_ == Drag::Move || drag_ == Drag::Band || drag_ == Drag::Trim;
    if (!vertical && drag_ != Drag::Start && drag_ != Drag::End && drag_ != Drag::Draw &&
        drag_ != Drag::Ruler && drag_ != Drag::Stretch)
        return;
    if (!dragAutoRepeat_) {
        dragAutoRepeat_ = true;
        beginDragAutoRepeat(ArrangementView::kAutoRepeatMs);
    }
    panel.root.arrangement.followPaused = true;
    const auto left = time.left;
    time.pan(ArrangementView::edgeScrollStep(to_.x - area.getX(), area.getWidth()));
    if (vertical)
        keys.scrollBy(ArrangementView::edgeScrollStep(to_.y - area.getY(), area.getHeight()), area.getHeight());
    if (time.left != left)
        panel.repaint();
}
void NoteEditor::mouseDrag(const juce::MouseEvent &e) {
    updateDrag(e, true);
}
void NoteEditor::updateDrag(const juce::MouseEvent &e, bool scroll) {
    const auto *clip = panel.details();
    if (clip == nullptr || drag_ == Drag::None)
        return;
    // A small slip must not select time or change a marker. Notes themselves follow
    // the first pixel for magnetic snapping.
    pastSlop_ = pastSlop_ || movedPastSlop(e);
    if (!pastSlop_ && (drag_ == Drag::Band || drag_ == Drag::Chance || drag_ == Drag::Deviation))
        return;
    to_ = e.getPosition();
#if JUCE_MAC
    copying_ = drag_ == Drag::Move && e.mods.isAltDown();
#else
    copying_ = drag_ == Drag::Move && e.mods.isCtrlDown();
#endif
    const auto area = notesArea();
    if (scroll && pastSlop_) // neither a held click nor a release scrolls
        scrollDrag(area);
    const auto previousTicks = dragTicks_;
    const bool draggingNotes = drag_ == Drag::Move || drag_ == Drag::Start || drag_ == Drag::End;
    const auto *anchor = draggingNotes ? note_edits_detail::find(*clip, anchor_) : nullptr;
    if (draggingNotes) {
        const double moved = dragDistanceTicks();
        dragTicks_ = std::llround(moved);
        if (moved != 0 && anchor != nullptr && snapping(e.mods)) {
            // Follow the pointer until the first grid line approaches. Snap the grabbed note's moving
            // edge from then on, and apply its delta to the whole selection (manual 10.2.1).
            const auto origin = ClipWindow::of(*clip).toArrangement(
                anchor->startTicks + (drag_ == Drag::End ? anchor->durationTicks : 0));
            const auto target = origin + dragTicks_;
            const auto firstLine = time.snap(origin, moved > 0);
            constexpr double magneticPixels = 4.;
            const auto remaining = moved > 0 ? firstLine - target : target - firstLine;
            const auto distance = static_cast<double>(remaining) / textproj::kPPQ * time.scale;
            if (distance <= std::min(magneticPixels, time.gridQuarters() * time.scale / 2.)) {
                const auto below = time.snap(target, false), above = time.snap(target, true);
                const auto distanceBelow = target - below, distanceAbove = above - target;
                const bool nearerBelow = distanceBelow < distanceAbove || (distanceBelow == distanceAbove && moved < 0);
                const auto nearest = nearerBelow ? below : above;
                const auto line = moved > 0 ? std::max(nearest, firstLine) : std::min(nearest, firstLine);
                dragTicks_ = line - origin;
            }
        }
    }
    if (drag_ == Drag::Move) {
        const auto a = dragStartKey_;
        const int maxY = std::max(0, std::min(area.getHeight(), keys.contentHeight() - keys.scrollY) - 1);
        const auto b = keys.keyAt(std::clamp(to_.y - area.getY(), 0, maxY));
        if (keys.isFolded()) {
            const auto rowA = a ? keys.rowOf(*a) : std::nullopt;
            const auto rowB = b ? keys.rowOf(*b) : std::nullopt;
            const int rowDelta = rowA && rowB ? clampedRowDelta(*rowB - *rowA) : 0;
            if (anchor != nullptr && (rowDelta != dragRows_ || previousTicks != dragTicks_))
                audition(clip->trackId, steppedKey(anchor->key, rowDelta), anchor->velocity);
            dragRows_ = rowDelta;
            dragKeys_ = 0;
        } else {
            int low = kNoteKeys - 1, high = 0;
            const auto widenRange = [&](const engine::ClipDetails &of) {
                const auto *selection = selectionFor(of.id);
                if (!selection || selection->empty())
                    return;
                for (const auto &n : of.notes)
                    if (selection->contains(n.id)) {
                        low = std::min(low, static_cast<int>(n.key));
                        high = std::max(high, static_cast<int>(n.key));
                    }
            };
            widenRange(*clip);
            if (!panel.focus())
                for (const auto &layer : panel.others())
                    widenRange(layer.details);
            const int keyDelta = a && b && low <= high ? std::clamp(*b - *a, -low, kNoteKeys - 1 - high) : 0;
            if (anchor != nullptr && (keyDelta != dragKeys_ || previousTicks != dragTicks_))
                audition(clip->trackId, anchor->key + keyDelta, anchor->velocity);
            dragKeys_ = keyDelta;
            dragRows_ = 0;
        }
    } else if (drag_ == Drag::Chance || drag_ == Drag::Deviation) {
        shapePreview_.clear();
        otherShapePreview_.clear();
        if (const auto* held = note_edits_detail::find(*clip,anchor_)) {
            if (drag_ == Drag::Chance) {
                const int delta = chanceAt(to_.y)*100-held->probability;
                for (const auto* n : chanceTargets())
                    shapePreview_.emplace_back(n->id,std::clamp(n->probability+delta,0,10000));
                if (!panel.focus())
                    for (const auto &layer : panel.others()) {
                        const auto *selection = selectionFor(layer.details.id);
                        if (!selection || selection->empty())
                            continue;
                        std::unordered_set<std::int64_t> groups;
                        for (const auto &n : layer.details.notes)
                            if (selection->contains(n.id) && n.variation.group)
                                groups.insert(n.variation.group);
                        auto &preview = otherShapePreview_[layer.details.id];
                        for (const auto &n : layer.details.notes)
                            if (selection->contains(n.id) || groups.contains(n.variation.group))
                                preview.emplace_back(n.id, std::clamp(n.probability + delta, 0, 10000));
                    }
            } else {
                const auto lane = velocityArea().withTrimmedTop(1);
                const int delta = velocityAt(to_.y,lane.getY()+5,lane.getHeight()-10)-held->velocity;
                for (const auto& n : clip->notes)
                    if (isSelected(n.id)) shapePreview_.emplace_back(n.id,std::clamp(delta,1-n.velocity,127-n.velocity));
            }
        }
    } else if (drag_ == Drag::ChanceSize) {
        chanceHeight_ = std::max(kLaneFloor,laneFrom_ + from_.y-to_.y);
        keys.clampScroll(notesArea().getHeight());
    } else if (drag_ == Drag::Velocity) {
        velocityDrag();
    } else if (drag_ == Drag::LaneDraw) {
        laneDrawStroke(e.mods);
    } else if (drag_ == Drag::Draw) {
        drawFreehand();
    } else if (drag_ == Drag::LaneSize) {
        setLaneHeight(laneFrom_ + (from_.y - to_.y));
    } else if (drag_ == Drag::Stretch) {
        // The marker follows the pointer, on the nearest grid line unless snapping is bypassed; the
        // marker of a drag begun between the two stays between them.
        const auto origin = stretchPart_ == StretchPart::Middle ? stretchP_
                          : stretchPart_ == StretchPart::Start ? stretchA_ : stretchB_;
        const std::int64_t raw = origin + std::llround(dragDistanceTicks());
        auto at = raw;
        if (snapping(e.mods)) {
            const auto below = time.snap(raw, false), above = time.snap(raw, true);
            at = raw - below <= above - raw ? below : above;
        }
        stretchNow_ = stretchPart_ == StretchPart::Middle && stretchB_ - stretchA_ >= 2
                          ? std::clamp(at, stretchA_ + 1, stretchB_ - 1)
                          : at;
    } else if (drag_ == Drag::Zoom) {
        // Sideways scrolls; down zooms in and up out, around the pointer.
        time.pan(static_cast<double>(viewLast_.x - to_.x));
        time.zoom(std::pow(1.012, static_cast<double>(to_.y - viewLast_.y)), static_cast<double>(to_.x - rulerArea().getX()));
        viewLast_ = to_;
        panel.root.arrangement.followPaused = true;
        panel.repaint();
    } else if (drag_ == Drag::Keys) {
        // The piano dragged: up and down scrolls it; sideways zooms the key tracks, a step every six pixels.
        keys.scrollBy(viewLast_.y - to_.y, area.getHeight());
        if (const int steps = (to_.x - zoomFrom_) / 6; steps != 0) {
            keys.zoom(keys.keyHeight + steps, to_.y - area.getY(), area.getHeight());
            zoomFrom_ += steps * 6;
        }
        viewLast_ = to_;
    } else if (drag_ == Drag::Ruler) {
        if (!hasRulerDrag()) {
            cancelRulerDrag();
            return;
        }
        rulerDrag(e.mods);
    } else if (drag_ == Drag::Shape) {
        shapeStroke();
    } else if (drag_ == Drag::Trim) {
        trimStroke(e.mods);
    } else if (drag_ == Drag::Handle) {
        handleDrag();
    } else if (drag_ == Drag::Band) {
        // The notes the rectangle touches, added to what Shift kept.
        const auto band = juce::Rectangle<int>(dragAnchorPoint(), to_).toDouble();
        const bool extend = e.mods.isShiftDown();
        if (!extend && insert_) {
            // And the time it spans, from the insert marker, on the grid (manual 10.5.2).
            const auto at = time.tick(static_cast<double>(std::max(0, to_.x - area.getX())));
            head_ = snapping(e.mods) ? time.snap(at, dragDistanceTicks() > 0) : at;
            if (*head_ == *insert_)
                head_.reset();
        }
        const auto collect = [&](const engine::ClipDetails &of) {
            bandHits_.clear();
            for (const auto &note : of.notes)
                if (const auto box = boxOf(note, of); box && band.intersects(juce::Rectangle<double>(
                        box->x, static_cast<double>(box->y), box->width, static_cast<double>(box->height))))
                    bandHits_.push_back(note.id);
        };
        const auto &others = panel.others();
        const bool focus = panel.focus();
        if (!extend)
            std::erase_if(otherSelected_, [&](const auto &entry) {
                return focus || std::none_of(others.begin(), others.end(), [&](const auto &layer) {
                    return layer.details.id == entry.first;
                });
            });
        if (!focus)
            for (const auto &layer : others) {
                const auto id = layer.details.id;
                collect(layer.details);
                if (bandHits_.empty()) {
                    if (!extend)
                        otherSelected_.erase(id);
                    continue;
                }
                auto &selection = otherSelection(id);
                if (extend)
                    for (const auto hit : bandHits_)
                        selection.add(hit);
                else
                    selection.replaceBand({}, bandHits_);
            }
        collect(*clip);
        selected_.replaceBand(bandBase_, bandHits_);
    }
    repaint();
}
void NoteEditor::cancelDrags() {
    const bool ruler = cancelRulerDrag();
    const bool active = ruler || drag_ != Drag::None || stretchPart_ != StretchPart::None ||
                        handle_ != LaneHandle::None || !shapePreview_.empty() || !otherShapePreview_.empty() ||
                        !trimPreview_.empty() || !melody_.empty() || !stretchNotes_.empty() ||
                        !stretchOtherNotes_.empty();
    if (active) {
        picked_ = RulerPart::None;
        priorPicked_ = RulerPart::None;
    }
    drag_ = Drag::None;
    pastSlop_ = false;
    dragTicks_ = 0;
    dragKeys_ = 0;
    dragRows_ = 0;
    copying_ = false;
    shapePreview_.clear();
    otherShapePreview_.clear();
    trimPreview_.clear();
    handle_ = LaneHandle::None;
    stretchNotes_.clear();
    stretchOtherNotes_.clear();
    stretchPart_ = StretchPart::None;
    melody_.clear();
    bandBase_.clear();
    otherBandBase_.clear();
    bandHits_.clear();
    releasePianoPreview();
    if (active)
        repaint();
}
void NoteEditor::mouseUp(const juce::MouseEvent &e) {
    releasePianoPreview();
    // Finish the marker at the release height. A plain click only selects it.
    const bool variation = drag_ == Drag::Chance || drag_ == Drag::Deviation;
    if ((variation ? e.y != to_.y : e.getPosition() != to_) && (pastSlop_ || movedPastSlop(e)))
        updateDrag(e, false);
    const auto *clip = panel.details();
    if (drag_ == Drag::Ruler && !hasRulerDrag())
        cancelRulerDrag();
    const auto kind = std::exchange(drag_, Drag::None);
    const auto ticks = std::exchange(dragTicks_, 0);
    const int keysBy = std::exchange(dragKeys_, 0);
    const int rowsBy = std::exchange(dragRows_, 0);
    repaint();
    if (clip == nullptr) {
        cancelDrags();
        mouseMove(e);
        return;
    }
    const bool copy = std::exchange(copying_, false);
    if (kind == Drag::Move && keys.isFolded()) {
        const auto mapKey = [this, rowsBy](int key) noexcept { return steppedKey(key, rowsBy); };
        if (copy && (ticks != 0 || rowsBy != 0))
            commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
                return copyNotesMapped(of, ids, ticks, mapKey, ids.size() == 1 ? "Copy Note" : "Copy Notes");
            }));
        else if (!copy)
            commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
                return moveNotesMapped(of, ids, ticks, mapKey);
            }));
    } else if (kind == Drag::Move && copy && (ticks != 0 || keysBy != 0))
        commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return copyNotes(of, ids, ticks, keysBy, ids.size() == 1 ? "Copy Note" : "Copy Notes");
        }));
    else if (kind == Drag::Move)
        commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) { return moveNotes(of, ids, ticks, keysBy); }));
    else if (kind == Drag::Start)
        commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) { return trimNotes(of, ids, ticks); }));
    else if (kind == Drag::End)
        commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) { return resizeNotes(of, ids, ticks); }));
    else if (kind == Drag::Chance) {
        const auto values = std::exchange(shapePreview_, {});
        const auto otherValues = std::exchange(otherShapePreview_, {});
        MultiEdit multi;
        multi.edit.select = selected();
        const auto addChance = [&](const engine::ClipDetails &of, const VariationValues &changes) {
            if (changes.empty())
                return;
            auto entries = Payload::array();
            const std::map<std::uint64_t, int> map(changes.begin(), changes.end());
            for (const auto &n : of.notes)
                if (const auto it = map.find(n.id); it != map.end()) {
                    const int v = std::clamp(it->second, 0, 10000);
                    if (v != n.probability)
                        entries.push_back({{"note", n.id}, {"prob", v}});
                }
            if (!entries.empty())
                multi.edit.ops.push_back(note_edits_detail::op("note.setVariation",
                                                               {{"clip", of.id}, {"notes", std::move(entries)}},
                                                               "Change Chance"));
        };
        addChance(*clip, values);
        for (const auto &layer : panel.others()) {
            const auto found = otherValues.find(layer.details.id);
            if (found != otherValues.end())
                addChance(layer.details, found->second);
            if (const auto *selection = selectionFor(layer.details.id); selection != nullptr && !selection->empty())
                multi.otherSelect.emplace_back(layer.details.id, selection->ids());
        }
        commit(std::move(multi));
    } else if (kind == Drag::Deviation) {
        otherShapePreview_.clear();
        applyVariation(std::exchange(shapePreview_, {}), false);
    } else if (kind == Drag::Velocity || kind == Drag::LaneDraw) {
        const auto values = std::exchange(shapePreview_, {});
        const auto otherValues = std::exchange(otherShapePreview_, {});
        const char *label = kind == Drag::Velocity ? "Change Velocity" : "Draw Velocities";
        MultiEdit multi;
        multi.edit = drawVelocities(*clip, values, label);
        multi.edit.select = selected();
        for (const auto &layer : panel.others()) {
            if (const auto found = otherValues.find(layer.details.id);
                found != otherValues.end() && !found->second.empty() && multi.edit.refusal.empty()) {
                auto part = drawVelocities(layer.details, found->second, label);
                if (!part.refusal.empty()) {
                    multi.edit.ops.clear();
                    multi.edit.refusal = std::move(part.refusal);
                    break;
                }
                for (auto &o : part.ops)
                    multi.edit.ops.push_back(std::move(o));
            }
            if (const auto *selection = selectionFor(layer.details.id); selection != nullptr && !selection->empty())
                multi.otherSelect.emplace_back(layer.details.id, selection->ids());
        }
        commit(std::move(multi));
    } else if (kind == Drag::Shape) {
        const auto values = std::exchange(shapePreview_, {});
        commit(drawVelocities(*clip, values));
    } else if (kind == Drag::Handle) {
        const auto values = std::exchange(shapePreview_, {});
        const auto handle = std::exchange(handle_, LaneHandle::None);
        commit(drawVelocities(*clip, values,
                              handle == LaneHandle::Scale      ? "Scale Velocities"
                              : handle == LaneHandle::Compress ? "Compress Velocities"
                                                               : "Tilt Velocities"));
    } else if (kind == Drag::Trim) {
        const auto lengths = std::exchange(trimPreview_, {});
        const auto keep = selected();
        if (commit(trimNotesTo(*clip, lengths)) && !lengths.empty())
            select(keep);
    } else if (kind == Drag::LaneSize) {
        panel.keepSettings();
    } else if (kind == Drag::Stretch) {
        const auto timed = timeSelection().has_value() && !anySelected();
        const auto part = stretchPart_;
        const auto ownIds = stretchNotes_.ids();
        const auto otherStretch = std::exchange(stretchOtherNotes_, {});
        stretchNotes_.clear();
        const auto a = part == StretchPart::Start ? stretchNow_ : stretchA_, b = part == StretchPart::End ? stretchNow_ : stretchB_;
        MultiEdit multi;
        if (!ownIds.empty()) {
            const auto window = ClipWindow::of(*clip);
            multi.edit = remapNotes(*clip, ownIds, [&](std::int64_t source) {
                return window.toSource(stretchMap(window.toArrangement(source)));
            });
        }
        if (!timed) {
            multi.edit.select = selected();
            for (const auto &layer : panel.others()) {
                if (const auto found = otherStretch.find(layer.details.id);
                    found != otherStretch.end() && !found->second.empty() && multi.edit.refusal.empty()) {
                    const auto window = ClipWindow::of(layer.details);
                    auto partEdit = remapNotes(layer.details, found->second.ids(), [&](std::int64_t source) {
                        return window.toSource(stretchMap(window.toArrangement(source)));
                    });
                    if (!partEdit.refusal.empty()) {
                        multi.edit.ops.clear();
                        multi.edit.refusal = std::move(partEdit.refusal);
                        break;
                    }
                    for (auto &o : partEdit.ops)
                        multi.edit.ops.push_back(std::move(o));
                    multi.otherSelect.emplace_back(layer.details.id, std::move(partEdit.select));
                }
            }
        } else {
            multi.edit.select.clear();
        }
        stretchPart_ = StretchPart::None;
        if (commit(std::move(multi)) && timed) {
            otherSelected_.clear();
            selectTime(std::min(a, b), std::max(a, b));
        }
    } else if (kind == Drag::Ruler) {
        const auto part = std::exchange(rulerDrag_, RulerPart::None);
        const auto loop = std::exchange(loopPreview_, std::nullopt);
        const auto marker = std::exchange(markerPreview_, std::nullopt);
        panel.root.refreshHistoryControls();
        if (loop)
            panel.commit(setClipLoop(*clip, loop->first, loop->second));
        else if (marker)
            panel.commit(part == RulerPart::StartMarker ? setClipStart(*clip, *marker) : setClipEnd(*clip, *marker));
    } else if (kind == Drag::Draw) {
        drag_ = Drag::Draw;
        const auto steps = drawnSteps();
        const auto melody = drawnMelody();
        drag_ = Drag::None;
        melody_.clear();
        if (lockedStroke_)
            commit(drawNotes(*clip, steps, gridTicks(), drawKey_));
        else
            commit(drawMelody(*clip, melody, gridTicks()));
    }
    mouseMove(e);
}
void NoteEditor::mouseDoubleClick(const juce::MouseEvent &e) {
    const auto *clip = panel.details();
    if (clip == nullptr || e.mods.isPopupMenu())
        return;
    cancelDrags();
    if (const auto* n = markerAt(e.getPosition(),false); n && n->variation.deviation) {
        applyVariation({{n->id,0}},false);
        return;
    }
    if (rulerArea().contains(e.getPosition()) || keysArea().contains(e.getPosition())) {
        zoomToNotes();
        return;
    }
    if (drawMode_)
        return;
    const auto at = e.getPosition();
    const auto area = notesArea();
    // On a note, it deletes it; on empty space, it adds one a grid step long (manual 10.4).
    if (const auto *n = noteAt(at)) {
        commit(deleteNotes(*clip, {n->id}));
        return;
    }
    if (!area.contains(at))
        return;
    const auto key = keys.keyAt(at.y - area.getY());
    if (!key)
        return;
    const auto tick = time.tick(static_cast<double>(at.x - area.getX()));
    const auto start = snapping(e.mods) ? time.snap(tick, false) : tick;
    const auto track = clip->trackId;
    if (commit(addNote(*clip, ClipWindow::of(*clip).toSource(start), gridTicks(), *key)))
        audition(track, *key);
}
bool NoteEditor::keyPressed(const juce::KeyPress &key) {
    // Cancel the edit before ordinary Escape can clear the selection it acts on.
    if (key.getKeyCode() == juce::KeyPress::escapeKey &&
        (drag_ == Drag::Move || drag_ == Drag::Start || drag_ == Drag::End || drag_ == Drag::Band ||
         drag_ == Drag::Draw || drag_ == Drag::Velocity || drag_ == Drag::LaneDraw || drag_ == Drag::Shape ||
         drag_ == Drag::Handle || drag_ == Drag::Trim || drag_ == Drag::Stretch || drag_ == Drag::Chance ||
         drag_ == Drag::Deviation)) {
        if (drag_ == Drag::Band) {
            selected_.set(bandBase_);
            otherSelected_ = otherBandBase_;
            head_.reset();
        }
        cancelDrags();
        return true;
    }
    if (panel.toolsTab() >= 3 && panel.midiTools() && panel.midiTools()->keyPressed(key)) return true;
    if (!panel.finishTool()) return true;
    if (panel.root.playComputerMidiKey(key))
        return true;
    const auto k = nonLatinShortcutFallback(panel.root.computerMidiShortcut(key));
    const auto *clip = panel.details();
    if (clip == nullptr)
        return false;
    const auto code = k.getKeyCode();
    const auto mods = k.getModifiers();
    if ((code == 'G' || code == 'g') && mods.isCommandDown() && !mods.isAltDown() && clip->variationsAvailable)
        return groupNotes(mods.isShiftDown() ? kUngroupNotes : lastPlayOne_ ? kPlayOne : kPlayAll);
    if (chanceFocus_ && anySelected() && !mods.isCommandDown() && !mods.isAltDown() &&
        (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey)) {
        typedVelocity_.clear();
        changeChance((code == juce::KeyPress::upKey ? 1 : -1) * (mods.isShiftDown() ? 1 : 10), true);
        return true;
    }
    if (rulerKey(k))
        return true;
    {
        // A velocity typed for the selected notes (manual 10.5.12): digits, then Enter. A 0 typed
        // first is the deactivate key, as before.
        const auto digitKey = isShiftedDigitKey(k) ? stripShiftForDigit(k) : k;
        const auto digitCode = digitKey.getKeyCode();
        const auto digitMods = digitKey.getModifiers();
        const int digit = digitCode >= '0' && digitCode <= '9'                                              ? digitCode - '0'
                          : digitCode >= juce::KeyPress::numberPad0 && digitCode <= juce::KeyPress::numberPad9 ? digitCode - juce::KeyPress::numberPad0
                                                                                                               : -1;
        if (digit >= 0 && !digitMods.isAnyModifierKeyDown() && anySelected() && (chanceFocus_ || digit != 0 || typedVelocity_.isNotEmpty())) {
            if (typedVelocity_.length() < 3)
                typedVelocity_ << digit;
            repaint();
            return true;
        }
        if (typedVelocity_.isNotEmpty()) {
            const auto typed = std::exchange(typedVelocity_, {});
            repaint();
            if (code == juce::KeyPress::returnKey) {
                if (chanceFocus_) { changeChance(typed.getIntValue(),false); return true; }
                const int level = typed.getIntValue();
                applyAcross([level](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
                    std::vector<std::pair<std::uint64_t, int>> values;
                    values.reserve(ids.size());
                    for (const auto id : ids)
                        values.emplace_back(id, level);
                    return drawVelocities(of, values, "Set Velocity");
                });
                return true;
            }
            if (code == juce::KeyPress::backspaceKey) {
                typedVelocity_ = typed.dropLastCharacters(1);
                return true;
            }
            if (code == juce::KeyPress::escapeKey)
                return true;
        }
        // SC-235: Ctrl/Cmd changes velocity. Adding Shift extends the selection instead.
        if (mods.isCommandDown() && !mods.isAltDown() && anySelected() &&
            (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey)) {
            if (mods.isShiftDown())
                return walk(false, code == juce::KeyPress::upKey, true);
            const int by = code == juce::KeyPress::upKey ? 10 : -10;
            commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) { return changeVelocities(of, ids, by); }));
            return true;
        }
    }
    const auto *mappings = panel.root.commands().manager.getKeyMappings();
    auto mappedCommand = mappings->findCommandForKeyPress(k);
    if (mappedCommand == 0 && isShiftedDigitKey(k))
        mappedCommand = mappings->findCommandForKeyPress(stripShiftForDigit(k));
    if (insert_ && mappedCommand == AppCommands::PlayStop) {
        const auto range = timeSelection();
        panel.root.playOrStopFrom(range ? range->first : *insert_);
        return true;
    }
    // The Main panel's Set buttons from the keyboard (manual 41.8): Ctrl/Cmd with F9 sets the Start
    // marker, F10 the loop's start, F11 the loop's end, F12 the End marker.
    if (mods.isCommandDown() && !mods.isShiftDown() && !mods.isAltDown() && code >= juce::KeyPress::F9Key && code <= juce::KeyPress::F12Key) {
        using Field = ClipViewPanel::Field;
        panel.setFieldHere(code == juce::KeyPress::F9Key    ? Field::Start
                           : code == juce::KeyPress::F10Key ? Field::Position
                           : code == juce::KeyPress::F11Key ? Field::Length
                                                            : Field::End);
        return true;
    }
    // Time inside the clip (manual 10.7): Crop Clip, and the time commands over a time selection.
    if (mappedCommand == AppCommands::CropClip) {
        crop();
        return true;
    }
    if (const auto span = timeSelection()) {
        const bool both = mods.isCommandDown() && mods.isShiftDown() && !mods.isAltDown();
        if (both && (code == 'e' || code == 'E')) {
            const auto window = ClipWindow::of(*clip);
            const auto from = std::max(span->first, window.pos), to = std::min(span->second, window.end());
            if (from >= to || (from == window.pos && to == window.end()))
                return true;
            const auto snapshot = panel.root.current();
            if (!snapshot)
                return true;
            const auto id = clip->id, track = clip->trackId;
            const auto next = audio_drop_detail::newClipId(*snapshot);
            const bool cutStart = from > window.pos, cutEnd = to < window.end();
            const edit_plan::Options options{panel.root.editRate(), edit_plan::capturePolicy(panel.root.commandSettings())};
            auto &store = panel.root.editStore();
            const auto first = clip_edit::TimePoint{0, cutStart ? from : to};
            auto prepared = cutStart && cutEnd
                ? clip_edit::prepareSplit(store, id, next, next + 1, first, {0, to}, options)
                : clip_edit::prepareSplit(store, id, next, first, options);
            if (panel.root.commitEdit(std::move(prepared))) {
                auto &arrangement = panel.root.arrangement;
                auto &selection = arrangement.geometry.selection;
                selection.track = track;
                selection.toTrack = 0;
                selection.picked.clear();
                selection.clip = cutStart ? next : id;
                selection.pickedClips.clear();
                selection.insert = selection.start = from;
                selection.end = to;
                selection.marked = true;
                arrangement.changed();
            }
            return true;
        }
    }
    if (mappedCommand == AppCommands::DuplicateTime || mappedCommand == AppCommands::DeleteTime ||
        mappedCommand == AppCommands::InsertSilence) {
        if (timeSelection())
            timeCommand(mappedCommand == AppCommands::DuplicateTime ? TimeCommand::Duplicate
                        : mappedCommand == AppCommands::DeleteTime  ? TimeCommand::Delete
                                                                    : TimeCommand::Insert);
        return true;
    }
    // Delete is the editor's while it has the keyboard: with no note selected it does nothing,
    // and never reaches the arrangement's selection.
    if (mappedCommand == AppCommands::DeleteTrack) {
        (void)deleteSelectedNotes();
        return true;
    }
    // Quantize, Split or Chop, and Join are the editor's while it has the keyboard.
    if (mappedCommand == AppCommands::Quantize || mappedCommand == AppCommands::QuantizeSettings) {
        chooseContextItem(mappedCommand == AppCommands::Quantize ? kQuantize : kQuantizeSettings);
        return true;
    }
    if (mappedCommand == AppCommands::Split) {
        splitOrChop();
        return true;
    }
    if (mappedCommand == AppCommands::ConsolidateMidi) {
        join();
        return true;
    }
    if (mappedCommand == AppCommands::FitToTimeRange) {
        fitToRange();
        return true;
    }
    // Cut, Copy and Paste are the editor's while it has the keyboard (manual 10.5.4).
    if (mappedCommand == AppCommands::Copy) {
        copySelected();
        return true;
    }
    if (mappedCommand == AppCommands::Cut) {
        cutSelected();
        return true;
    }
    if (mappedCommand == AppCommands::Paste) {
        paste();
        return true;
    }
    if (mappedCommand == AppCommands::Duplicate) {
        // Duplicate is the editor's while it has the keyboard, with or without notes selected.
        duplicate();
        return true;
    }
    if (!mods.isAnyModifierKeyDown() && (code == 'n' || code == 'N') && !panel.others().empty()) {
        panel.setFocus(!panel.focus());
        return true;
    }
    if (mappedCommand == AppCommands::DrawMode)
        return panel.root.commands().key(key, panel.root);
    if (mappedCommand == AppCommands::FoldToNotes) {
        setFold(!folded_);
        return true;
    }
    if (mappedCommand == AppCommands::FoldToScale)
        return chooseContextItem(kFoldToScale);
    if (mappedCommand == AppCommands::HighlightScales)
        return chooseContextItem(kHighlightScale);
    if (code == juce::KeyPress::pageUpKey || code == juce::KeyPress::pageDownKey) {
        const bool up = code == juce::KeyPress::pageUpKey;
        const auto view = notesArea();
        if (mods.isCommandDown()) {
            time.pan((up ? -0.8 : 0.8) * view.getWidth());
            panel.root.arrangement.followPaused = true;
        } else {
            keys.page(up, mods.isShiftDown(), view.getHeight());
        }
        repaint();
        return true;
    }
    if (mappedCommand >= AppCommands::NarrowGrid && mappedCommand <= AppCommands::FixedGrid) {
        gridKey(mappedCommand - AppCommands::NarrowGrid + 1);
        return true;
    }
    if (mappedCommand == AppCommands::OptimizeWidth) {
        fitWidth();
        return true;
    }
    if (mappedCommand == AppCommands::OptimizeHeight) {
        fitHeight();
        return true;
    }
    if (mappedCommand == AppCommands::TimeZoomIn || mappedCommand == AppCommands::TimeZoomOut) {
        zoomTime(mappedCommand == AppCommands::TimeZoomIn);
        return true;
    }
    if (mappedCommand == AppCommands::ExpandClipView) {
        // The Clip View at its full height, and back (manual 10.2).
        panel.root.toggleClipViewFull();
        return true;
    }
    if (mappedCommand == AppCommands::ZoomToSelection) {
        zoomToNotes();
        return true;
    }
    if (mappedCommand == AppCommands::ZoomBack) {
        zoomBack();
        return true;
    }
    if (mappedCommand == AppCommands::SelectAll) {
        selectAllNotes();
        return true;
    }
    if (code == juce::KeyPress::escapeKey && (anySelected() || timeSelection())) {
        // Esc collapses the note selection and the time selection (manual 10.5.2).
        head_.reset();
        select({});
        return true;
    }
    if (code == juce::KeyPress::returnKey && !mods.isAnyModifierKeyDown())
        return toggleTimeAndNotes();
    if (k == juce::KeyPress('f', juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier, 0)) {
        // Show or hide the note filters (as measured on Live: Ctrl+Shift+F is the filter bar's key).
        panel.showFilters(!panel.filtersShown());
        return true;
    }
    if (mappedCommand == AppCommands::InvertSelection) {
        invertSelection();
        return true;
    }
    {
        const bool sideways = code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey;
        const bool upDown = code == juce::KeyPress::upKey || code == juce::KeyPress::downKey;
        const bool forward = code == juce::KeyPress::rightKey || code == juce::KeyPress::downKey;
        const auto window = ClipWindow::of(*clip);
        // Home and End take the insert marker to the clip's start and end.
        if ((code == juce::KeyPress::homeKey || code == juce::KeyPress::endKey) && !mods.isAnyModifierKeyDown()) {
            placeMarker(code == juce::KeyPress::homeKey ? window.pos : window.end(), false);
            return true;
        }
        // At the measured 69 pixels per beat, a nudge is 1/69 beat. Round the distance once
        // so a step back restores the original tick, even when the start was off grid.
        if (sideways && mods.isAltDown() && !mods.isCommandDown() && !mods.isShiftDown()) {
            const auto pixel = std::max<std::int64_t>(1, std::llround(static_cast<double>(textproj::kPPQ) / time.scale));
            const auto by = forward ? pixel : -pixel;
            if (anySelected()) {
                auto edit = across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
                    return moveNotes(of, ids, by, 0);
                });
                for (auto &op : edit.edit.ops)
                    op.label = "Move Notes";
                if (commit(std::move(edit)))
                    auditionSelected();
            } else if (const auto span = timeSelection()) {
                placeMarker(forward ? span->second : span->first, false);
            } else {
                placeMarker(std::clamp<std::int64_t>(insert_.value_or(window.pos) + by, window.pos, window.end()), false);
            }
            return true;
        }
        if (code == juce::KeyPress::upKey && !anySelected() && !mods.isCommandDown()) {
            if (mods.isAltDown() && !mods.isShiftDown() && timeSelection())
                return true;
            if (mods.isShiftDown() && !mods.isAltDown()) {
                const auto from = head_.value_or(insert_.value_or(window.pos));
                std::optional<std::int64_t> next;
                for (const auto &n : clip->notes) {
                    const auto start = window.toArrangement(n.startTicks);
                    if (start > from && start <= window.end() && (!next || start < *next))
                        next = start;
                }
                if (next) {
                    if (!insert_)
                        insert_ = window.pos;
                    placeMarker(*next, true);
                }
                return true;
            }
        }
        if (mods.isAltDown() && !mods.isCommandDown() && (sideways || upDown))
            return walk(sideways, forward, mods.isShiftDown());
        // With no note selected, left and right move the insert marker by the grid; with Shift they
        // select time from it; over a time selection, an arrow alone collapses it to that side.
        if (sideways && !anySelected() && !mods.isCommandDown() && !mods.isAltDown()) {
            const bool extend = mods.isShiftDown();
            if (const auto span = timeSelection(); span && !extend) {
                placeMarker(forward ? span->second : span->first, false);
                return true;
            }
            if (extend && !insert_)
                insert_ = window.pos;
            const auto from = extend ? head_.value_or(*insert_) : insert_.value_or(window.pos);
            placeMarker(std::clamp(time.nextGridLine(from, forward), window.pos, window.end()), extend);
            return true;
        }
    }
    // 0 (or a remapped Deactivate shortcut) deactivates the selected notes, or activates them when all are off (manual 10.5.7).
    if (mappedCommand == AppCommands::DeactivateSelected && anySelected()) {
        (void)deactivateSelectedNotes();
        return true;
    }
    if (mods.isCommandDown() || mods.isAltDown() || !anySelected())
        return false;
    // The arrows move the selected notes by the grid and by a key; with Shift, up and down move an
    // octave and left and right change the length (manual 10.5.4, 10.5.5).
    if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) {
        const auto by = code == juce::KeyPress::rightKey ? gridTicks() : -gridTicks();
        const bool lengthen = mods.isShiftDown();
        if (commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return lengthen ? resizeNotes(of, ids, by) : moveNotes(of, ids, by, 0);
        })) && !lengthen)
            auditionSelected();
        return true;
    }
    if (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey) {
        if (!mods.isShiftDown() && keys.isFolded()) {
            const int rowDelta = clampedRowDelta(code == juce::KeyPress::upKey ? -1 : 1);
            if (rowDelta != 0 &&
                commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
                    return moveNotesMapped(of, ids, 0, [this, rowDelta](int key) noexcept { return steppedKey(key, rowDelta); });
                })))
                auditionSelected();
            return true;
        }
        const int by = (code == juce::KeyPress::upKey ? 1 : -1) * (mods.isShiftDown() ? 12 : 1);
        if (commit(across([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) { return moveNotes(of, ids, 0, by); })))
            auditionSelected();
        return true;
    }
    return false;
}
void NoteEditor::showClip() {
    cancelDrags();
    picked_ = RulerPart::None;
    fitPending_ = true;
    resized();
}
void NoteEditor::resized() {
    const auto area = notesArea();
    preview_.setBounds(2, barsHeight() + 1, kKeysWidth - 4, kRulerHeight - 2);
    if (fitPending_ && area.getWidth() > 0 && area.getHeight() > 0) {
        if (const auto *clip = panel.details()) {
            fitPending_ = false;
            // From the first shown clip's start (or active loop start) to the last one's end.
            updateTimeBounds();
            auto [from, to] = visibleClipRange(*clip);
            auto every = clip->notes;
            for (const auto &layer : panel.others()) {
                const auto [otherFrom, otherTo] = visibleClipRange(layer.details);
                from = std::min(from, otherFrom);
                to = std::max(to, otherTo);
                every.insert(every.end(), layer.details.notes.begin(), layer.details.notes.end());
            }
            const auto length = std::max<std::int64_t>(textproj::kPPQ, to - from);
            time.fit(from, from + length + length / 24, area.getWidth(), false);
            // Live opens on the notes; an empty clip opens around middle C. Fold stays as the user
            // left it and folds to the shown clip's notes (SC-237).
            insert_.reset();
            head_.reset();
            keys.keyHeight = KeyTracks::kDefaultHeight;
            if (folded_ && !every.empty()) {
                setFold(true);
            } else if (!folded_ && !drumNames_.empty()) {
                refold();
                keys.scrollY = 0;
            } else {
                keys.unfold(area.getHeight());
                const auto range = keyRange(every);
                keys.show(range ? range->low : 60, range ? range->high : 71, area.getHeight());
            }
        }
    }
    keys.clampScroll(area.getHeight());
    updateCursor();
}
bool NoteEditor::resizeNoteLane(const juce::MouseEvent& e, float factor) {
    if (!e.mods.isAltDown() || e.y < notesArea().getBottom() || e.y >= getHeight()) return false;
    const bool chance = !chanceArea().isEmpty() && e.y >= chanceArea().getY();
    const int height = (chance ? chanceArea() : velocityArea()).getHeight();
    const int next = juce::roundToInt(static_cast<float>(height)*std::clamp(factor,0.25f,4.f));
    if (chance && velocityLane_) {
        chanceHeight_ = std::clamp(next,kLaneFloor,std::max(kLaneFloor,getHeight()));
        keys.clampScroll(notesArea().getHeight());
        repaint();
    } else {
        setLaneHeight(std::max(kLaneFloor,next));
        panel.keepSettings();
    }
    return true;
}
void NoteEditor::mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &w) {
    if (resizeNoteLane(e,1.f+w.deltaY)) return;
    const auto area = notesArea();
    if (e.mods.isAltDown()) {
        // Alt/Option and the wheel zoom the key tracks (manual 10.2).
        if (w.deltaY == 0.f) return;
        int steps = w.deltaY > 0 ? 1 : -1;
        if (w.isSmooth) {
            constexpr double kSmoothZoomStep = 0.15;
            if ((smoothKeyHeightWheel_ > 0. && w.deltaY < 0.f) || (smoothKeyHeightWheel_ < 0. && w.deltaY > 0.f))
                smoothKeyHeightWheel_ = 0.;
            smoothKeyHeightWheel_ += static_cast<double>(w.deltaY);
            steps = static_cast<int>(std::trunc(smoothKeyHeightWheel_ / kSmoothZoomStep));
            if (steps == 0)
                return;
            smoothKeyHeightWheel_ -= static_cast<double>(steps) * kSmoothZoomStep;
        } else {
            smoothKeyHeightWheel_ = 0.;
        }
        keys.zoom(keys.keyHeight + steps * 2, e.y - area.getY(), area.getHeight());
    } else if (!timeWheel(time, e, w, area, panel.root.commands().zoomOnSelection(),
                          [this] { return wheelZoomAnchor(); }))
        keys.scrollBy(static_cast<int>(std::lround(-w.deltaY * 180.f)), area.getHeight());
    else {
        panel.root.arrangement.followPaused = true; // a scroll or zoom in time pauses Follow
        panel.repaint(panel.gridBox());
    }
    mouseMove(e);
    repaint();
}
std::optional<std::int64_t> NoteEditor::wheelZoomAnchor() const {
    if (const auto span = timeSelection())
        return std::midpoint(span->first, span->second);
    if (const auto span = selectedNoteSpan())
        return std::midpoint(span->first, span->second);
    return insert_;
}
void NoteEditor::mouseMagnify(const juce::MouseEvent &e, float factor) {
    if (resizeNoteLane(e,factor)) return;
    if (timeMagnify(time, factor, static_cast<double>(e.position.x) - notesArea().getX())) {
        panel.root.arrangement.followPaused = true;
        panel.repaint(panel.gridBox());
        mouseMove(e);
        repaint();
    }
}
std::vector<juce::Rectangle<int>> NoteEditor::textAreas() const {
    auto out = labels_;
    out.push_back(preview_.getBounds().reduced(2, 0));
    out.push_back(rulerArea());
    return out;
}
void NoteEditor::paint(juce::Graphics &g) {
    labels_.clear();
    g.fillAll(look::lane);
    const auto* hovered = hover_ ? noteAt(*hover_) : nullptr;
    if (!hovered && hover_) hovered = markerAt(*hover_,true);
    const auto highlights = [hovered](const engine::ClipNote& note) {
        return hovered && (hovered->id == note.id || (hovered->variation.group && hovered->variation.group == note.variation.group));
    };
    const auto ruler = rulerArea(), area = notesArea(), keyboard = keysArea(), velocity = velocityArea();
    g.setColour(look::band);
    g.fillRect(0, 0, kKeysWidth, area.getY());
    const auto *clip = panel.details();
    if (barsHeight() > 0) {
        // The loop bars: each clip's in its colour, the edited clip's outlined; with Focus on the
        // others are grey.
        g.fillRect(kKeysWidth, 0, getWidth() - kKeysWidth, barsHeight());
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(kKeysWidth, 0, getWidth() - kKeysWidth, barsHeight());
        for (std::size_t i = 0; i <= panel.others().size(); ++i) {
            const auto bar = loopBar(i);
            const auto own = i == 0 ? panel.colour() : panel.others()[i - 1].colour;
            g.setColour(i != 0 && panel.focus() ? look::neutral : own);
            g.fillRect(bar);
            if (i == 0) {
                g.setColour(look::ink);
                g.drawRect(bar, 1);
            }
        }
    }
    if (clip == nullptr || time.meters == nullptr) {
        g.fillRect(ruler);
        return;
    }
    const auto &meters = *time.meters;
    paintRuler(g, ruler, time, meters);
    const bool songScale = panel.root.reader().get() && panel.root.reader().get()->scaleMode.has_value();
    const int octaveRoot = songScale && clip->scale.local ? static_cast<int>(clip->scale.root) : 0;
    const auto scaleColour = songScale ? look::scaleColour() : look::accent;
    g.setColour(look::band.brighter(.12f));
    g.fillRect(scrubArea());
    // The stretch markers' strip, between the scrub area and the key tracks.
    g.setColour(look::lane.darker(0.25f));
    g.fillRect(stretchArea());
    if (const auto brace = loopBrace()) {
        // The loop brace (manual 8.2.2): over the loop's window, lit while the clip loops.
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(ruler);
        const auto lit = picked_ == RulerPart::Loop ? look::band.contrasting() : look::textOnBand;
        g.setColour(clip->loopEnabled ? lit : lit.withAlpha(0.35f));
        g.fillRect(brace->getStart(), ruler.getY() + 1, std::max(1, brace->getLength()), 3);
        g.fillRect(brace->getStart(), ruler.getY() + 1, 2, 6);
        g.fillRect(brace->getEnd() - 2, ruler.getY() + 1, 2, 6);
    }
    {
        // The clip's Start and End markers (manual 8.8): flags along the ruler's foot, pointing into the clip.
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(ruler);
        const auto foot = static_cast<float>(ruler.getBottom());
        for (const bool end : {false, true}) {
            const auto x = static_cast<float>(markerX(end));
            juce::Path flag;
            flag.addTriangle(x, foot - 8.f, x + (end ? -6.f : 6.f), foot - 4.f, x, foot);
            g.setColour(picked_ == (end ? RulerPart::EndMarker : RulerPart::StartMarker) ? look::band.contrasting() : look::textOnBand);
            g.fillPath(flag);
        }
    }
    const auto window = ClipWindow::of(*clip);
    const int rows = keys.rowCount();
    const int firstRow = std::max(0, keys.scrollY / std::max(1, keys.keyHeight));
    {
        // Black-key tracks are darker. An octave line marks the lower edge of each C track (manual 10.1).
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(area);
        for (int row = firstRow; row < rows; ++row) {
            const int y = area.getY() + row * keys.keyHeight - keys.scrollY;
            if (y >= area.getBottom())
                break;
            const int key = *keys.keyOfRow(row);
            g.setColour(blackKey(key) ? look::noteBlackRow : look::noteWhiteRow);
            g.fillRect(area.getX(), y, area.getWidth(), keys.keyHeight);
            if (highlightScale && clip->scale.local && inScale(key, static_cast<int>(clip->scale.root), clip->scale.mask)) {
                // Highlight Scale (manual 10.6): the scale's key tracks are tinted.
                g.setColour(scaleColour.withAlpha(0.13f));
                g.fillRect(area.getX(), y, area.getWidth(), keys.keyHeight);
            }
            if (key % 12 == octaveRoot && !keys.isFolded()) {
                g.setColour(look::noteOctaveLine);
                g.fillRect(area.getX(), y + keys.keyHeight - 1, area.getWidth(), 1);
            }
        }
        paintGrid(g, area, time, meters);
        shadeOutside(g, area, time, window);
        // The notes: the clip's colour, lighter as the velocity falls; a deactivated note is grey
        // (manual 10.5.7).
        // The other shown clips' notes, under the edited clip's: each in its own clip's colour, or
        // grey while Focus is on (manual 10.8).
        for (const auto &layer : panel.others()) {
            const auto *selection = panel.focus() ? nullptr : selectionFor(layer.details.id);
            for (const auto &stored : layer.details.notes) {
                const auto note = shownIn(stored, layer.details.id);
                const auto box = boxOf(note, layer.details);
                if (!box || box->x > static_cast<double>(area.getRight()) || box->x + box->width < area.getX() ||
                    box->y >= area.getBottom() || box->y + box->height <= area.getY())
                    continue;
                const juce::Rectangle<float> r(static_cast<float>(box->x), static_cast<float>(box->y),
                                               static_cast<float>(box->width), static_cast<float>(box->height));
                g.setColour(panel.focus() || !note.active ? look::noteInactive : layer.colour);
                g.fillRect(r);
                g.setColour(look::outline.withAlpha(0.7f));
                g.drawRect(r, 1.f);
                if (selection && selection->contains(note.id) && r.getWidth() > 4.f) {
                    g.setColour(look::textBright);
                    g.drawRect(r.reduced(1.f), 1.f);
                }
            }
        }
        const auto base = panel.colour();
        const auto draw = [&](const engine::ClipNote &note) {
            const auto box = boxOf(note);
            if (!box || box->x > static_cast<double>(area.getRight()) || box->x + box->width < area.getX() ||
                box->y >= area.getBottom() || box->y + box->height <= area.getY())
                return;
            const auto fill = noteFill(note);
            const juce::Rectangle<float> r(static_cast<float>(box->x), static_cast<float>(box->y),
                                           static_cast<float>(box->width), static_cast<float>(box->height));
            g.setColour(fill);
            g.fillRect(r);
            g.setColour(look::outline);
            g.drawRect(r, 1.f);
            if ((note.probability < 10000 || note.variation.group) && r.getWidth() >= 7.f && r.getHeight() >= 7.f) {
                juce::Path flag;
                const float x = r.getX()+1.f, y = r.getY()+1.f;
                flag.addTriangle(x,y,x+5.f,y,x,y+5.f);
                g.setColour(fill.contrasting());
                g.fillPath(flag);
            }
            // A selected note: a light line inside its edge.
            if ((isSelected(note.id) || (note.variation.group && highlights(note))) && r.getWidth() > 4.f && r.getHeight() > 4.f) {
                g.setColour(look::textBright);
                g.drawRect(r.reduced(1.f), 1.f);
            }
        };
        for (const auto &stored : clip->notes) {
            // A copy-drag shows the original before its preview.
            if (copying_ && drag_ == Drag::Move && isSelected(stored.id))
                draw(stored);
            draw(shown(stored));
        }
        if (drag_ == Drag::Draw) {
            // The stroke held: the notes it would draw.
            const auto step = gridTicks();
            for (const auto &drawn : drawnMelody()) {
                engine::ClipNote ghost;
                ghost.key = static_cast<std::uint8_t>(drawn.key);
                ghost.startTicks = drawn.start;
                ghost.durationTicks = step;
                if (const auto box = boxOf(ghost)) {
                    const juce::Rectangle<float> r(static_cast<float>(box->x), static_cast<float>(box->y),
                                                   static_cast<float>(box->width), static_cast<float>(box->height));
                    g.setColour(base.withAlpha(0.7f));
                    g.fillRect(r);
                    g.setColour(look::outline);
                    g.drawRect(r, 1.f);
                }
            }
        }
        if (const auto span = timeSelection()) {
            // The time selection: a lighter band down the key tracks.
            const int left = area.getX() + static_cast<int>(std::clamp(time.x(span->first), -1e6, 1e6));
            const int right = area.getX() + static_cast<int>(std::clamp(time.x(span->second), -1e6, 1e6));
            g.setColour(look::textBright.withAlpha(0.16f));
            g.fillRect(juce::Rectangle<int>(left, area.getY(), std::max(1, right - left), area.getHeight()).getIntersection(area));
        } else if (insert_) {
            // The insert marker: a thin line down the key tracks.
            const int x = area.getX() + static_cast<int>(std::clamp(time.x(*insert_), -1e6, 1e6));
            g.setColour(look::text);
            g.fillRect(x, area.getY(), 1, area.getHeight());
        }
        if (drag_ == Drag::Stretch && stretchPart_ == StretchPart::Middle && stretchSpan()) {
            const int x = area.getX() + static_cast<int>(std::clamp(time.x(stretchNow_), -1e6, 1e6));
            g.setColour(look::textBright.withAlpha(0.7f));
            g.fillRect(x, area.getY(), 1, area.getHeight());
        }
        if (drag_ == Drag::Trim) {
            g.setColour(look::textBright.withAlpha(0.8f));
            const int startY = dragAnchorPoint().y;
            g.fillRect(to_.x, std::min(startY, to_.y), 1, std::max(1, std::abs(to_.y - startY)));
        }
        if (drag_ == Drag::Band) {
            const juce::Rectangle<int> band(dragAnchorPoint(), to_);
            g.setColour(look::textBright.withAlpha(0.18f));
            g.fillRect(band);
            g.setColour(look::textBright.withAlpha(0.7f));
            g.drawRect(band, 1);
        }
    }
    if (const auto pair = stretchSpan()) {
        // The Note Stretch markers: a pair of downward pointers in the stretch strip above the key tracks.
        const auto strip = stretchArea();
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(strip);
        const auto top = static_cast<float>(strip.getY());
        for (const auto tick : {pair->first, pair->second}) {
            const auto x = static_cast<float>(area.getX()) + static_cast<float>(std::clamp(time.x(tick), -1e6, 1e6));
            juce::Path pointer;
            pointer.addTriangle(x - 4.f, top + 1.f, x + 4.f, top + 1.f, x, top + static_cast<float>(kStretchHeight));
            g.setColour(look::textBright);
            g.fillPath(pointer);
            g.setColour(look::outline);
            g.strokePath(pointer, juce::PathStrokeType(1.f));
        }
    }
    {
        // The note ruler: Live's piano, the Cs named (C3 is middle C).
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(keyboard);
        const int blackWidth = keyboard.getWidth() * 3 / 5;
        g.setColour(look::pianoWhite);
        g.fillRect(keyboard);
        g.setFont(look::font(std::min(look::fontSmall, static_cast<float>(keys.keyHeight)), false));
        for (int row = firstRow; row < rows; ++row) {
            const int y = keyboard.getY() + row * keys.keyHeight - keys.scrollY;
            if (y >= keyboard.getBottom())
                break;
            const int key = *keys.keyOfRow(row);
            const bool sounding = keySounding(key);
            if (!drumNames_.empty()) {
                g.setColour(sounding ? look::accent : look::pianoWhite);
                g.fillRect(keyboard.getX(), y, keyboard.getWidth(), keys.keyHeight);
                g.setColour(look::pianoLine);
                g.fillRect(keyboard.getX(), y + keys.keyHeight - 1, keyboard.getWidth(), 1);
                if (keys.keyHeight >= 9) {
                    const juce::Rectangle<int> name(keyboard.getX() + 2, y, keyboard.getWidth() - 4, keys.keyHeight);
                    labels_.push_back(name);
                    g.setColour(look::ink);
                    g.drawText(named(key), name, juce::Justification::centredLeft);
                }
                continue;
            }
            if (blackKey(key)) {
                g.setColour(look::pianoBlack);
                g.fillRect(keyboard.getX(), y, blackWidth, keys.keyHeight);
            } else if (keys.isFolded() || key % 12 == 0 || key % 12 == 5) {
                // The lines between E and F, and between B and C, where two white keys meet.
                g.setColour(look::pianoLine);
                g.fillRect(keyboard.getX(), y + keys.keyHeight - 1, keyboard.getWidth(), 1);
            }
            if (clip->scale.local && inScale(key, static_cast<int>(clip->scale.root), clip->scale.mask)) {
                // Scale Mode (manual 8.2.4): the scale's keys are marked on the piano; with
                // Highlight Scale, the root more strongly.
                const bool tonic = (key % 12 + 12 - static_cast<int>(clip->scale.root) % 12) % 12 == 0;
                g.setColour(scaleColour.withAlpha(highlightScale && tonic ? 0.9f : 0.45f));
                g.fillRect(keyboard.getX(), y + 1, highlightScale && tonic ? 6 : 4, std::max(1, keys.keyHeight - 2));
            }
            if (sounding) {
                g.setColour(look::accent);
                g.fillRect(keyboard.getX(), y + 1, blackKey(key) ? blackWidth : keyboard.getWidth() - 1,
                           std::max(1, keys.keyHeight - 2));
            }
            if ((key % 12 == octaveRoot || keys.isFolded()) && keys.keyHeight >= 9) {
                const juce::Rectangle<int> name(keyboard.getRight() - 26, y, 24, keys.keyHeight);
                labels_.push_back(name);
                // A black key ends partway through its right-aligned octave label.
                const juce::String label(named(key));
                const auto drawLabel = [&](juce::Rectangle<int> part, juce::Colour colour) {
                    juce::Graphics::ScopedSaveState saved(g);
                    if (g.reduceClipRegion(part)) {
                        g.setColour(colour);
                        g.drawText(label, name, juce::Justification::centredRight);
                    }
                };
                auto white = keyboard;
                if (blackKey(key))
                    drawLabel(white.removeFromLeft(blackWidth), sounding ? look::ink : look::pianoWhite);
                drawLabel(white, sounding && !blackKey(key) ? look::ink : look::pianoBlack);
            }
        }
        g.setColour(look::outline);
        g.fillRect(keyboard.getRight() - 1, keyboard.getY(), 1, keyboard.getHeight());
    }
    if (const auto chance = chanceArea(); !chance.isEmpty()) {
        juce::Graphics::ScopedSaveState state(g);
        g.setColour(look::band);
        g.fillRect(0,chance.getY(),getWidth(),1);
        g.setColour(look::panel);
        g.fillRect(0,chance.getY()+1,kKeysWidth,chance.getHeight()-1);
        const juce::Rectangle<int> name(2,chance.getY()+4,kKeysWidth-4,12);
        g.setFont(look::font(look::fontSmall));
        g.setColour(look::text);
        g.drawText("Chance",name,juce::Justification::centredLeft);
        g.setFont(look::font(look::fontTiny));
        g.drawFittedText(chanceReadout(),name.translated(0,17),juce::Justification::centredLeft,1);
        const auto lane = chance.withTrimmedTop(1);
        g.reduceClipRegion(lane);
        g.setColour(look::lane.darker(0.08f));
        g.fillRect(lane);
        paintGrid(g,lane,time,meters);
        std::unordered_set<std::int64_t> groups;
        for (const auto& stored : clip->notes) {
            const auto n = shown(stored);
            if (n.variation.group && !groups.insert(n.variation.group).second) continue;
            const float x = static_cast<float>(lane.getX()+time.x(window.toArrangement(n.startTicks)));
            const float y = static_cast<float>(lane.getBottom()-5) - static_cast<float>(lane.getHeight()-10)*n.probability/10000.f;
            juce::Path handle;
            if (!n.variation.group) handle.addEllipse(x-3.f,y-3.f,6.f,6.f);
            else if (n.variation.playOne) handle.addTriangle(x-4.f,y+3.f,x+4.f,y+3.f,x,y-4.f);
            else handle.addQuadrilateral(x,y-4.f,x+4.f,y,x,y+4.f,x-4.f,y);
            g.setColour(highlights(n) || isSelected(n.id) ? look::textBright : look::text);
            g.fillRect(x,y,1.f,static_cast<float>(lane.getBottom())-y);
            g.strokePath(handle,juce::PathStrokeType(2.f));
            g.setColour(highlights(n) ? look::textBright : panel.colour());
            g.fillPath(handle);
        }
    }
    if (!velocity.isEmpty()) {
        // The Velocity lane (manual 10.6): a marker for each note, as high as its velocity.
        juce::Graphics::ScopedSaveState state(g);
        g.setColour(look::band);
        g.fillRect(0, velocity.getY(), getWidth(), 1);
        g.setColour(look::panel);
        g.fillRect(0, velocity.getY() + 1, kKeysWidth, velocity.getHeight() - 1);
        const auto lane = velocity.withTrimmedTop(1);
        g.reduceClipRegion(lane);
        g.setColour(look::lane.darker(0.08f));
        g.fillRect(lane);
        paintGrid(g, lane, time, meters);
        const double top = lane.getY() + 5, height = lane.getHeight() - 10;
        for (const auto &stored : clip->notes) {
            const auto note = shown(stored);
            const float x = static_cast<float>(lane.getX() + time.x(window.toArrangement(note.startTicks)));
            if (x < static_cast<float>(lane.getX()) - 4.f || x > static_cast<float>(lane.getRight()) + 4.f)
                continue;
            const float y = static_cast<float>(velocityY(note.velocity, top, height));
            if (note.variation.deviation) {
                const int limit = std::clamp(note.velocity + note.variation.deviation,1,127);
                const float end = static_cast<float>(velocityY(limit,top,height));
                g.setColour(panel.colour().withAlpha(0.48f));
                g.fillRect(x-3.f,std::min(y,end),7.f,std::abs(end-y));
            }
            g.setColour(note.active ? look::text : look::noteOff);
            g.fillRect(x, y, 1.f, static_cast<float>(lane.getBottom()) - y);
            g.setColour(note.active ? panel.colour() : look::mutedClip);
            g.fillEllipse(x - 2.5f, y - 2.5f, 6.f, 6.f);
            g.setColour(isSelected(note.id) ? look::textBright : look::outline);
            g.drawEllipse(x - 2.5f, y - 2.5f, 6.f, 6.f, 1.f);
            if (note.variation.deviation) {
                g.setColour(look::ink);
                g.fillEllipse(x-1.f,y-1.f,2.5f,2.5f);
            }
        }
    }
    if (!velocity.isEmpty()) {
        const juce::Rectangle<int> name(2, velocity.getY() + 3, kKeysWidth - 6, 12);
        labels_.push_back(name);
        g.setColour(look::text);
        g.setFont(look::font(look::fontSmall));
        g.drawText("Velocity", name, juce::Justification::centredLeft);
        // The line tool's chooser (ADR-0241 d2): the shared button (language.png part B), lit while a
        // line tool is chosen.
        const auto shape = shapeBox();
        controls::button(g, shape.toFloat(), shape_ == LaneShape::Pointer ? controls::ButtonState::Rest : controls::ButtonState::On,
                         kLaneShapeNames[static_cast<std::size_t>(shape_)], look::fontTiny);
        labels_.push_back(shape);
        // The selected notes' velocity, or their range, or the value being typed (manual 10.5.12).
        const auto readout = readoutBox();
        labels_.push_back(readout);
        g.setColour(typedVelocity_.isNotEmpty() ? look::textBright : look::text);
        g.setFont(look::font(look::fontTiny));
        g.drawText(velocityReadout(), readout, juce::Justification::centredLeft);
        const auto frame = selectedVelocityFrame();
        for (const auto handle : {LaneHandle::TiltLeft, LaneHandle::TiltRight, LaneHandle::Scale, LaneHandle::Compress})
            if (const auto box = handleBox(handle, frame); !box.isEmpty()) {
                g.setColour(look::textBright);
                g.fillRect(box);
                g.setColour(look::outline);
                g.drawRect(box, 1);
            }
        if (drag_ == Drag::Shape && shape_ != LaneShape::Paint) {
            g.setColour(look::textBright.withAlpha(0.6f));
            g.drawLine(static_cast<float>(from_.x), static_cast<float>(from_.y), static_cast<float>(to_.x),
                       static_cast<float>(to_.y), 1.f);
        }
    }
}

// ---------------------------------------------------------------------------------------------
SampleEditor::SampleEditor(ClipViewPanel &p) : panel(p) {
    time.clipEditor = true;
    time.grid.narrow = 0;
    setTitle("Sample Editor");
    setWantsKeyboardFocus(true);
    setOpaque(true);
    addChildComponent(playhead);
}
SampleEditor::~SampleEditor() {
    dismissPopups();
}
void SampleEditor::dismissPopups() {
    if (auto *prompt = loopLengthPrompt_.getComponent()) {
        loopLengthPrompt_ = nullptr;
        delete prompt;
    }
}
std::int64_t SampleEditor::sourceSecondsToTicks(double seconds) const noexcept {
    const auto *node = panel.node();
    const auto *snapshot = panel.root.reader().get();
    if (node && snapshot && snapshot->tempo) {
        const auto &tempo = *snapshot->tempo;
        return tempo.secondsToTicks(tempo.ticksToSeconds(node->posTicks) + seconds) - node->posTicks;
    }
    return std::llround(seconds * (2. * textproj::kPPQ));
}
double SampleEditor::sourceTicksToSeconds(std::int64_t ticks) const noexcept {
    const auto *node = panel.node();
    const auto *snapshot = panel.root.reader().get();
    if (node && snapshot && snapshot->tempo) {
        const auto &tempo = *snapshot->tempo;
        return tempo.ticksToSeconds(node->posTicks + ticks) - tempo.ticksToSeconds(node->posTicks);
    }
    return static_cast<double>(ticks) / (2. * textproj::kPPQ);
}
std::int64_t SampleEditor::sourceTick(std::int64_t arrangementTick) const noexcept {
    const auto *clip = panel.details();
    if (!clip)
        return 0;
    auto window = ClipWindow::of(*clip);
    const auto *node = panel.node();
    if (node)
        window.pos = node->posTicks;
    if (node && node->audio && !node->audio->warpEnabled && node->contentOffsetNs)
        return sourceSecondsToTicks(static_cast<double>(*node->contentOffsetNs) * 1e-9 +
                                    sourceTicksToSeconds(arrangementTick - window.pos));
    return window.toSource(arrangementTick);
}
std::pair<std::int64_t, std::int64_t> SampleEditor::sourceRange(std::int64_t from, std::int64_t to) const {
    auto range = std::pair{sourceTick(from), sourceTick(to)};
    const auto *node = panel.node();
    if (node && node->loopEnabled && node->audio && node->audio->mediaInfo) {
        const auto rate = static_cast<double>(node->audio->mediaInfo->sampleRate.value_or(0));
        const ClipSourceMap source(*node, panel.root.reader().tempo(), rate, panel.root.editRate(),
                                   std::span<const WarpMarker>(markers_));
        if (const auto repeated = source.repeatedRangeAcross(from, to)) {
            const auto rulerTick = [&](const ClipSourceMap::LoopPosition &position) {
                return position.warpTicks ? std::llround(*position.warpTicks) : sourceSecondsToTicks(position.seconds);
            };
            if (repeated->from)
                range.first = rulerTick(*repeated->from);
            range.second = rulerTick(repeated->to);
        }
    }
    return range;
}
std::int64_t SampleEditor::playheadTick(std::int64_t arrangementTick) const {
    const auto *node = panel.node();
    if (node && node->loopEnabled && node->audio && node->audio->mediaInfo) {
        const auto rate = static_cast<double>(node->audio->mediaInfo->sampleRate.value_or(0));
        const ClipSourceMap source(*node, panel.root.reader().tempo(), rate, panel.root.editRate(),
                                   std::span<const WarpMarker>(markers_));
        if (const auto repeated = source.repeatedPositionAt(arrangementTick))
            return repeated->warpTicks ? std::llround(*repeated->warpTicks) : sourceSecondsToTicks(repeated->seconds);
    }
    return sourceTick(arrangementTick);
}
bool SampleEditor::playFromInsert() {
    return insert_ && playFromSource(*insert_);
}
bool SampleEditor::playFromSource(std::int64_t tick) {
    const auto *clip = panel.details();
    const auto *node = panel.node();
    const auto refuse = [&] {
        panel.root.say("Choose a point in this clip's placed playback range.");
        return false;
    };
    if (!clip || !node || !node->audio || node->posTicks < 0 || tick < 0 || tick >= sourceEnd_)
        return refuse();

    const auto start = startMarker();
    const auto *tempo = panel.root.reader().tempo();
    std::optional<std::int64_t> repeated;
    if (clip->loopEnabled) {
        const auto first = clip->loopStartTicks;
        const auto length = loopLengthOf(*clip);
        if (first < 0 || length <= 0 || first > std::numeric_limits<std::int64_t>::max() - length || tick >= first + length)
            return refuse();
        if (tick < start && tick >= first && node->audio->warpEnabled) {
            const auto rate = node->audio->mediaInfo ? node->audio->mediaInfo->sampleRate.value_or(0) : 0;
            const ClipSourceMap source(*node, tempo, static_cast<double>(rate), panel.root.editRate(),
                                       std::span<const WarpMarker>(markers_));
            repeated = source.preparedLoopTarget(tick);
            if (!repeated) {
                const auto earlier = (start - tick) % length;
                const auto ahead = earlier == 0 ? 0 : length - earlier;
                if (ahead > std::numeric_limits<std::int64_t>::max() - node->posTicks)
                    return refuse();
                repeated = node->posTicks + ahead;
            }
        }
    } else if (tick >= endMarker()) {
        return refuse();
    }
    auto target = node->posTicks;
    if (repeated) {
        target = *repeated;
    } else if (tick < start) {
        return refuse();
    } else if (!node->audio->warpEnabled && node->contentOffsetNs && tempo && tick != start) {
        if (tick > std::numeric_limits<std::int64_t>::max() - node->posTicks)
            return refuse();
        const auto seconds = tempo->ticksToSeconds(node->posTicks + tick) -
                             static_cast<double>(*node->contentOffsetNs) * 1e-9;
        target = tempo->secondsToTicks(seconds);
    } else {
        if (start < 0 && tick > std::numeric_limits<std::int64_t>::max() + start)
            return refuse();
        const auto elapsed = tick - start;
        if (elapsed > std::numeric_limits<std::int64_t>::max() - target)
            return refuse();
        target += elapsed;
    }
    if (target < node->posTicks || target - node->posTicks >= node->lengthTicks)
        return refuse();
    if (!panel.root.playFrom(target))
        return false;
    panel.root.arrangement.followPaused = false;
    return true;
}
void SampleEditor::frame() {
    if (panel.audio())
        if (const auto *waveforms = panel.root.arrangement.waveforms)
            if (const auto delivered = waveforms->delivered(); delivered != waveformsSeen_) {
                waveformsSeen_ = delivered;
                repaint();
            }
    const auto area = waveArea();
    const auto tick = panel.root.timelineTick();
    const auto *node = panel.node();
    const bool inClip = node && tick >= node->posTicks && tick - node->posTicks < node->lengthTicks;
    const bool playing = panel.audio() && panel.root.playing() && inClip;
    const auto source = playing ? playheadTick(tick) : sourceTick(tick);
    auto x = time.x(source);
    if (playing && panel.root.state().follow && !panel.root.arrangement.followPaused &&
        source >= 0 && source < sourceEnd_ && area.getWidth() > 0 && (x < 0 || x >= area.getWidth())) {
        time.left = static_cast<double>(source) / textproj::kPPQ;
        x = 0.;
        repaint();
    }
    const int pixel = static_cast<int>(std::clamp(x, -1e7, 1e7));
    playhead.setVisible(playing && x >= 0. && x < area.getWidth());
    playhead.setBounds(area.getX() + pixel, area.getY(), 1, area.getHeight());
}
juce::Rectangle<int> SampleEditor::waveArea() const noexcept {
    const auto top = kRulerHeight + kScrubHeight + (markers_.empty() ? 2 : 3) * kMarkerHeight;
    return {0, top, getWidth(), std::max(0, getHeight() - top)};
}
juce::Rectangle<int> SampleEditor::scrubArea() const noexcept {
    return {0, kRulerHeight, getWidth(), kScrubHeight};
}
juce::Rectangle<int> SampleEditor::warpMarkerArea() const noexcept {
    return markers_.empty() ? juce::Rectangle<int>{} : juce::Rectangle<int>{0, waveArea().getY() - kMarkerHeight, getWidth(), kMarkerHeight};
}
// SC-764: playback reflects time on the Warp map, not frames inside its segments.
// The same reflection converts in both directions. Gestures stay in displayed ticks.
std::int64_t SampleEditor::reflectWarpTick(std::int64_t tick) const noexcept {
    const auto *node = panel.node();
    return node && node->audio && node->audio->reverse && !markers_.empty() ? markers_.back().tick - tick : tick;
}
const WarpMarker *SampleEditor::warpMarkerAt(int x) const noexcept {
    if (markers_.size() < 3)
        return nullptr;
    const WarpMarker *nearest = nullptr;
    double distance = 5.;
    for (auto marker = markers_.begin() + 1; marker != markers_.end() - 1; ++marker) {
        const auto at = std::abs(time.x(reflectWarpTick(marker->tick)) - x);
        if (at <= distance) {
            distance = at;
            nearest = &*marker;
        }
    }
    return nearest;
}
bool SampleEditor::warpMarkerKey(bool right, bool select) {
    const auto *node = panel.node();
    if (!node || !node->audio || markers_.size() < 3 || (!select && !selectedWarpFrame_))
        return false;
    cancelMarkerDrag();
    const bool reverse = node->audio->reverse;
    const bool forward = right != reverse;
    const auto first = markers_.begin() + 1, last = markers_.end() - 1;
    auto marker = selectedWarpFrame_ ? std::find_if(first, last, [this](const auto &m) {
        return m.sourceFrame == *selectedWarpFrame_;
    }) : last;
    if (select) {
        const auto insertTick = insert_.value_or(right ? 0 : sourceEnd_);
        const auto origin = marker != last ? marker->tick : (reverse ? sourceEnd_ - insertTick : insertTick);
        if (forward) {
            marker = std::upper_bound(first, last, origin, [](auto tick, const WarpMarker &m) { return tick < m.tick; });
            if (marker == last)
                return true;
        } else {
            marker = std::lower_bound(first, last, origin, [](const WarpMarker &m, auto tick) { return m.tick < tick; });
            if (marker == first)
                return true;
            --marker;
        }
        selectedWarpFrame_ = marker->sourceFrame;
        sourceRange_.reset();
        syncWarpDeleteCommand();
        const auto x = time.x(reverse ? sourceEnd_ - marker->tick : marker->tick);
        if (x < 0. || x >= getWidth())
            time.pan(x - getWidth() * .5);
        repaint();
        return true;
    }
    if (marker == last)
        return false;
    const auto quarters = time.grid.snap ? time.gridQuarters() : 1. / time.scale;
    const auto step = std::max<std::int64_t>(1, std::llround(quarters * textproj::kPPQ));
    const auto space = forward ? (marker + 1)->tick - marker->tick : marker->tick - (marker - 1)->tick;
    if (step < space)
        panel.root.commitEdit(clip_edit::prepareWarpMarkerEdit(panel.root.editStore(), node->id,
            clip_edit::WarpMarkerChange::Move, {marker->sourceFrame, marker->tick + (forward ? step : -step)}, panel.root.editRate()));
    return true;
}
bool SampleEditor::inWarpSelection(const WarpMarker &marker) const noexcept {
    const auto *node = panel.node();
    if (!sourceRange_ || !node || !node->audio || marker.tick <= 0 || marker.tick >= sourceEnd_)
        return false;
    const auto tick = node->audio->reverse ? sourceEnd_ - marker.tick : marker.tick;
    return tick >= sourceRange_->first && tick < sourceRange_->second;
}
bool SampleEditor::hasSelectedWarpMarker() const noexcept {
    return !markers_.empty() && panel.node() &&
           (selectedWarpFrame_ || (sourceRange_ && std::ranges::any_of(markers_, [this](const auto &m) { return inWarpSelection(m); })));
}
void SampleEditor::syncWarpDeleteCommand() {
    const bool active = hasSelectedWarpMarker();
    if (active == warpDeleteActive_)
        return;
    warpDeleteActive_ = active;
    panel.root.commands().manager.commandStatusChanged();
}
bool SampleEditor::deleteWarpMarker() {
    if (!selectedWarpFrame_ && sourceRange_ && panel.node()) {
        std::vector<std::int64_t> frames;
        for (const auto &marker : markers_)
            if (inWarpSelection(marker))
                frames.push_back(marker.sourceFrame);
        if (frames.empty())
            return false;
        if (panel.root.commitEdit(clip_edit::prepareDeleteWarpMarkers(panel.root.editStore(), panel.node()->id,
                                                                      frames, panel.root.editRate()))) {
            std::erase_if(markers_, [&](const WarpMarker &marker) {
                return std::ranges::binary_search(frames, marker.sourceFrame);
            });
            syncWarpDeleteCommand();
            repaint();
        }
        return true;
    }
    if (!selectedWarpFrame_ || markers_.empty() || !panel.node())
        return false;
    if (drag_ == Drag::WarpMarker)
        cancelMarkerDrag();
    const auto frame = *selectedWarpFrame_;
    selectedWarpFrame_.reset();
    syncWarpDeleteCommand();
    panel.root.commitEdit(clip_edit::prepareWarpMarkerEdit(panel.root.editStore(), panel.node()->id,
        clip_edit::WarpMarkerChange::Remove, {frame, 0}, panel.root.editRate()));
    repaint();
    return true;
}
void SampleEditor::mouseDoubleClick(const juce::MouseEvent &e) {
    const auto *node = panel.node();
    const auto at = e.getPosition();
    const auto upperWave = waveArea().withHeight(waveArea().getHeight() / 2);
    if (!node || markers_.empty() || e.mods.isPopupMenu() ||
        (!warpMarkerArea().contains(at) && !upperWave.contains(at)))
        return;
    if (warpMarkerArea().contains(at)) {
        if (const auto *marker = warpMarkerAt(at.x)) {
            selectedWarpFrame_ = marker->sourceFrame;
            deleteWarpMarker();
            return;
        }
    }
    const auto tick = reflectWarpTick(std::clamp(time.tick(at.x), std::int64_t{0}, sourceEnd_));
    const auto frame = std::llround(warpedWaveformFrame(markers_, static_cast<double>(tick), false));
    if (frame <= 0 || frame >= markers_.back().sourceFrame)
        return;
    if (panel.root.commitEdit(clip_edit::prepareWarpMarkerEdit(panel.root.editStore(), node->id,
            clip_edit::WarpMarkerChange::Add, {frame, tick}, panel.root.editRate()))) {
        selectedWarpFrame_ = frame;
        syncWarpDeleteCommand();
    }
    repaint();
}
void SampleEditor::showClip() {
    if (!cancelMarkerDrag())
        drag_ = Drag::None;
    fitPending_ = true;
    fitWaveHeight_ = false;
    insert_.reset();
    sourceRange_.reset();
    selectedWarpFrame_.reset();
    markerRegionSelected_ = false;
    warpContextTick_.reset();
    syncWarpDeleteCommand();
}
void SampleEditor::updateSource() {
    markers_.clear();
    const auto *clip = panel.details();
    const auto *node = panel.node();
    sourceEnd_ = clip ? std::max<std::int64_t>(1, endMarkerOf(*clip)) : 0;
    if (node && node->audio) {
        const auto &audio = *node->audio;
        if (audio.warpEnabled && audio.warpMarkers && audio.sourceLengthFrames > 0)
            if (auto map = adi::audio::readWarpMap(*audio.warpMarkers, static_cast<std::uint64_t>(audio.sourceLengthFrames)))
                markers_ = std::move(map.markers);
        if (!markers_.empty()) {
            sourceEnd_ = markers_.back().tick;
        } else if (audio.mediaInfo && audio.mediaInfo->sampleRate.value_or(0) > 0) {
            const auto nativeRate = static_cast<double>(*audio.mediaInfo->sampleRate);
            const auto rate = audio.warpEnabled ? nativeRate : adi::audio::pitchedSampleRate(nativeRate, audio.transposeSemis);
            if (rate > 0.)
                sourceEnd_ = std::max<std::int64_t>(1, sourceSecondsToTicks(static_cast<double>(audio.sourceLengthFrames) / rate));
        }
    }
    if (selectedWarpFrame_ && std::ranges::find(markers_, *selectedWarpFrame_, &WarpMarker::sourceFrame) == markers_.end())
        selectedWarpFrame_.reset();
    if (sourceRange_ && sourceRange_->second > sourceEnd_)
        sourceRange_.reset();
    syncWarpDeleteCommand();
    resized();
    repaint();
}
double SampleEditor::sourceBpm() const noexcept {
    const auto *node = panel.node();
    if (!node || !node->audio || !node->audio->mediaInfo)
        return 0;
    return audio::sourceTempoBpm(markers_, static_cast<double>(node->audio->mediaInfo->sampleRate.value_or(0)));
}
void SampleEditor::resized() {
    if (fitPending_ && getWidth() > 0 && sourceEnd_ > 0) {
        fitPending_ = false;
        const auto margin = std::max<std::int64_t>(textproj::kPPQ / 24, sourceEnd_ / 24);
        time.fit(0, sourceEnd_ + margin, getWidth(), false);
    }
}
std::int64_t SampleEditor::startMarker() const noexcept {
    if (const auto *node = panel.node())
        return sourceTick(node->posTicks);
    const auto *clip = panel.details();
    return clip ? clip->startMarkerTicks : 0;
}
std::int64_t SampleEditor::endMarker() const noexcept {
    const auto *node = panel.node();
    const auto *clip = panel.details();
    if (node && node->audio && !node->audio->warpEnabled && clip) {
        if (node->sourceEndNs && clip->endMarkerTicks)
            return sourceSecondsToTicks(static_cast<double>(*node->sourceEndNs) * 1e-9);
        if (!clip->endMarkerLocal && node->contentOffsetNs)
            return sourceSecondsToTicks(static_cast<double>(*node->contentOffsetNs) * 1e-9 +
                                        sourceTicksToSeconds(node->lengthTicks));
    }
    return clip ? endMarkerOf(*clip) : 0;
}
double SampleEditor::frameAt(std::int64_t tick, double rate, const engine::AudioClipSource &audio) const noexcept {
    if (!markers_.empty())
        return warpedWaveformFrame(markers_, static_cast<double>(tick), audio.reverse);
    const auto length = static_cast<double>(audio.sourceLengthFrames);
    const auto frame = std::clamp(sourceTicksToSeconds(tick) * rate, 0., length);
    return audio.reverse ? length - frame : frame;
}
std::int64_t SampleEditor::tickAt(int x, const juce::ModifierKeys &mods) const noexcept {
    const auto raw = time.tick(x);
#if JUCE_MAC
    const bool bypass = mods.isCommandDown();
#else
    const bool bypass = mods.isAltDown();
#endif
    if (time.grid.snap == bypass)
        return std::clamp(raw, std::int64_t{0}, sourceEnd_);
    const auto padding = BeatGrid(panel.beatOrigin(), panel.meter()).padding;
    const auto lo = time.snap(raw + padding, false) - padding;
    const auto hi = time.snap(raw + padding, true) - padding;
    return std::clamp(raw - lo <= hi - raw ? lo : hi, std::int64_t{0}, sourceEnd_);
}
void SampleEditor::mouseDown(const juce::MouseEvent &e) {
    if (!cancelMarkerDrag())
        drag_ = Drag::None;
    pressMoved_ = false;
    const auto *clip = panel.details();
    if (!clip)
        return;
    if (e.mods.isPopupMenu()) {
        const auto at = e.getPosition();
        if (!warpMarkerArea().contains(at) && !waveArea().contains(at))
            return;
        const auto *marker = warpMarkerArea().contains(at) ? warpMarkerAt(at.x) : nullptr;
        warpContextTick_ = marker ? reflectWarpTick(marker->tick) : tickAt(at.x, e.mods);
        focusIfShowing(*this);
        if (onWarpContextMenu) {
            onWarpContextMenu(at);
        } else {
            juce::Component::SafePointer<SampleEditor> safe(this);
            warpContextMenu().showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
                [safe, clipId = clip->id, anchor = warpContextTick_, range = sourceRange_](int item) {
                    if (safe && safe->panel.clip() == clipId && safe->warpContextTick_ == anchor && safe->sourceRange_ == range)
                        safe->chooseWarpContextItem(item);
                });
        }
        return;
    }
    if (!e.mods.isLeftButtonDown())
        return;
    focusIfShowing(*this);
    gestureClip_ = clip->id;
    drag_ = Drag::None;
    last_ = e.getPosition();
    if (scrubArea().contains(last_) || (last_.y < kRulerHeight && e.mods.isShiftDown())) {
        // Match the Arrangement scrub strip's unquantized transport position.
        const auto point = time.tick(last_.x);
        if (playFromSource(point)) {
            insert_ = point;
            repaint();
        }
        return;
    }
    downTick_ = tickAt(last_.x, e.mods);
    if (markerRegionSelected_ && waveArea().contains(last_) && e.mods.isCommandDown() && !e.mods.isAltDown()) {
        using Field = ClipViewPanel::Field;
        // The key that makes this click the shortcut is also macOS' key for leaving the grid.
        // Here it is the shortcut only, so the marker lands on the grid on every system.
        const auto at = tickAt(last_.x, e.mods.withoutFlags(juce::ModifierKeys::commandModifier));
        panel.setField(e.mods.isShiftDown() ? Field::End : Field::Start, at);
        return;
    }
    priorRegionSelected_ = markerRegionSelected_;
    markerRegionSelected_ = false;
    if (warpMarkerArea().contains(last_)) {
        sourceRange_.reset();
        if (const auto *marker = warpMarkerAt(last_.x)) {
            selectedWarpFrame_ = marker->sourceFrame;
            drag_ = Drag::WarpMarker;
            dragGeneration_ = panel.root.committedGeneration();
            original_ = preview_ = reflectWarpTick(marker->tick);
            panel.root.refreshHistoryControls();
        } else {
            selectedWarpFrame_.reset();
        }
        syncWarpDeleteCommand();
        repaint();
        return;
    }
    selectedWarpFrame_.reset();
    const auto near = [&](std::int64_t tick) { return std::abs(time.x(tick) - last_.x) <= 5.; };
    if (last_.y < kRulerHeight) {
        drag_ = Drag::Ruler;
    } else if (last_.y < scrubArea().getBottom() + kMarkerHeight && clip->loopEnabled && panel.loopAvailable()) {
        const auto first = clip->loopStartTicks, end = first + loopLengthOf(*clip);
        if (near(first)) {
            drag_ = Drag::LoopStart;
            original_ = first;
        } else if (near(end)) {
            drag_ = Drag::LoopEnd;
            original_ = end;
        } else if (last_.x > time.x(first) && last_.x < time.x(end)) {
            drag_ = Drag::Loop;
            original_ = first;
        }
    } else if (last_.y < waveArea().getY()) {
        const auto start = startMarker(), end = endMarker();
        if (near(start) || near(end)) {
            const bool left = std::abs(time.x(start) - last_.x) <= std::abs(time.x(end) - last_.x);
            drag_ = left ? Drag::Start : Drag::End;
            original_ = left ? start : end;
        }
    } else {
        insert_ = downTick_;
        sourceRange_.reset();
        drag_ = Drag::SourceRange;
        repaint();
    }
    syncWarpDeleteCommand();
    dragGeneration_ = panel.root.committedGeneration();
    markerRegionSelected_ = hasMarkerDrag();
    preview_ = original_;
    if (markerRegionSelected_)
        panel.root.refreshHistoryControls();
}
void SampleEditor::mouseDrag(const juce::MouseEvent &e) {
    const auto *clip = panel.details();
    if (drag_ == Drag::None || !clip || clip->id != gestureClip_)
        return;
    if (markerPressed() && !hasMarkerDrag()) {
        cancelMarkerDrag();
        return;
    }
    // Nothing moves until the pointer has really moved: a click on a marker with a slip of a pixel writes nothing.
    pressMoved_ = pressMoved_ || movedPastSlop(e);
    if (!pressMoved_)
        return;
    panel.root.arrangement.followPaused = true;
    if (drag_ == Drag::SourceRange) {
        const auto end = tickAt(e.x, e.mods);
        if (end != downTick_)
            sourceRange_ = std::pair{std::min(downTick_, end), std::max(downTick_, end)};
        else
            sourceRange_.reset();
        repaint();
        return;
    }
    if (drag_ == Drag::Ruler) {
        time.pan(static_cast<double>(last_.x - e.x));
        time.zoom(std::pow(1.012, static_cast<double>(e.y - last_.y)), static_cast<double>(e.x));
    } else {
        auto low = std::int64_t{0}, high = sourceEnd_;
        const auto first = clip->loopStartTicks, length = loopLengthOf(*clip);
        switch (drag_) {
        case Drag::Start: high = std::min(high, endMarker() - 1); break;
        case Drag::End: low = startMarker() + 1; break;
        case Drag::LoopStart: high = std::min(high, first + length - 1); break;
        case Drag::LoopEnd: low = first + 1; break;
        case Drag::Loop: high = std::max<std::int64_t>(0, high - length); break;
        case Drag::WarpMarker: {
            if (!selectedWarpFrame_ || markers_.size() < 3)
                return;
            const auto marker = std::ranges::find(markers_, *selectedWarpFrame_, &WarpMarker::sourceFrame);
            if (marker == markers_.begin() || marker >= markers_.end() - 1)
                return;
            const auto previous = reflectWarpTick((marker - 1)->tick);
            const auto next = reflectWarpTick((marker + 1)->tick);
            low = std::min(previous, next) + 1;
            high = std::max(previous, next) - 1;
            break;
        }
        default: break;
        }
        preview_ = std::clamp(original_ + tickAt(e.x, e.mods) - downTick_, low, std::max(low, high));
    }
    last_ = e.getPosition();
    repaint();
}
void SampleEditor::cancelDrags() {
    if (drag_ == Drag::None) return;
    const bool markerCancelled = cancelMarkerDrag();
    const bool active = markerCancelled || drag_ != Drag::None;
    drag_ = Drag::None;
    pressMoved_ = false;
    gestureClip_ = 0;
    sourceRange_.reset();
    if (active)
        repaint();
}
void SampleEditor::mouseUp(const juce::MouseEvent &e) {
    // The release can carry the final movement, even before the first preview.
    if (drag_ == Drag::SourceRange || e.getPosition() != last_)
        mouseDrag(e);
    const bool wasMarker = markerPressed();
    if (wasMarker && !hasMarkerDrag()) {
        cancelMarkerDrag();
        return;
    }
    const auto drag = std::exchange(drag_, Drag::None);
    if (drag == Drag::SourceRange)
        syncWarpDeleteCommand();
    if (wasMarker)
        panel.root.refreshHistoryControls();
    const auto *clip = panel.details();
    if (!clip || clip->id != gestureClip_ || drag == Drag::SourceRange || preview_ == original_)
        return;
    const auto first = clip->loopStartTicks, length = loopLengthOf(*clip);
    using Field = ClipViewPanel::Field;
    switch (drag) {
    case Drag::Start: panel.setField(Field::Start, preview_); break;
    case Drag::End: panel.setField(Field::End, preview_); break;
    case Drag::LoopStart:
        if (panel.loopAvailable())
            panel.commit(setClipLoop(*clip, preview_, first + length - preview_));
        break;
    case Drag::LoopEnd: panel.setField(Field::Length, preview_ - first); break;
    case Drag::Loop: panel.setField(Field::Position, preview_); break;
    case Drag::WarpMarker:
        if (selectedWarpFrame_)
            panel.root.commitEdit(clip_edit::prepareWarpMarkerEdit(panel.root.editStore(), clip->id,
                clip_edit::WarpMarkerChange::Move, {*selectedWarpFrame_, reflectWarpTick(preview_)}, panel.root.editRate()));
        break;
    default: break;
    }
    repaint();
}
bool SampleEditor::command(int id) {
    const auto *clip = panel.details();
    if (!clip)
        return false;
    switch (id) {
    case AppCommands::TimeZoomIn:
    case AppCommands::TimeZoomOut: {
        const auto anchor = insert_.value_or(panel.root.playing() ? playheadTick(panel.root.timelineTick())
                                                                  : time.tick(getWidth() / 2.));
        time.zoomAround(id == AppCommands::TimeZoomIn ? ArrangementGeometry::kTimeZoomStep
                                                     : 1. / ArrangementGeometry::kTimeZoomStep, anchor);
        break;
    }
    case AppCommands::OptimizeHeight:
        fitWaveHeight_ = true;
        repaint();
        return true;
    case AppCommands::OptimizeWidth:
    case AppCommands::ZoomToSelection: {
        const bool whole = id == AppCommands::OptimizeWidth;
        const auto start = whole ? 0 : sourceRange_ ? sourceRange_->first : std::max<std::int64_t>(0, startMarker());
        const auto end = whole ? sourceEnd_ : sourceRange_ ? sourceRange_->second : std::max(start + 1, endMarker());
        const auto margin = std::max<std::int64_t>(1, (end - start) / 24);
        time.fit(start, end + margin, getWidth(), true, 1. / textproj::kPPQ);
        break;
    }
    case AppCommands::ZoomBack:
        time.back();
        break;
    case AppCommands::Quantize: {
        if (!canQuantize())
            return false;
        const auto onsets = transients();
        if (markers_.size() == 2 && (!onsets || onsets->empty())) {
            panel.root.say("Quantize Audio needs detected transients.");
            return true;
        }
        const auto frames = onsets ? std::span<const std::uint64_t>(*onsets) : std::span<const std::uint64_t>{};
        return panel.root.commitEdit(clip_edit::prepareQuantizeWarpMarkers(panel.root.editStore(), clip->id,
            std::llround(time.gridQuarters() * textproj::kPPQ), panel.root.editRate(), frames));
    }
    case AppCommands::InsertSilence:
        return true;
    default:
        return false;
    }
    panel.root.arrangement.followPaused = true;
    repaint();
    return true;
}
bool SampleEditor::canQuantize() const noexcept { return markers_.size() >= 2; }
std::shared_ptr<const std::vector<std::uint64_t>> SampleEditor::transients() {
    const auto *node = panel.node();
    auto *waveforms = panel.root.arrangement.waveforms;
    return waveforms && node && node->audio && node->audio->warpEnabled ? waveforms->transients(*node->audio) : nullptr;
}
namespace {
enum WarpContextItem {
    QuantizeSource = 1, PromoteSourceTransients, WarpSourceFromHere, WarpSourceStartAtTempo, WarpSourceStraight,
    WarpSourceSetTempo, WarpWholeSampleLoop, WarpSelectionLoop, ChooseWarpLoopLength, SetBeatOrigin
};
}
double SampleEditor::setTempo() const noexcept {
    const auto *tempo = panel.root.reader().tempo();
    return tempo ? tempo->bpmAt(panel.root.timelineTick()) : 120.;
}
std::int64_t SampleEditor::suggestedLoopBars(bool selection) const noexcept {
    const auto bar = panel.meter().barTicks();
    if (markers_.empty() || bar <= 0 || (selection && !sourceRange_))
        return 0;
    const auto from = selection ? sourceRange_->first : 0;
    const auto to = selection ? sourceRange_->second : markers_.back().tick;
    if (const auto *node = panel.node(); node && node->audio && node->audio->mediaInfo) {
        const auto rate = node->audio->mediaInfo->sampleRate.value_or(0);
        if (rate > 0) {
            const auto first = warpedWaveformFrame(markers_, static_cast<double>(from), node->audio->reverse);
            const auto last = warpedWaveformFrame(markers_, static_cast<double>(to), node->audio->reverse);
            const auto seconds = std::abs(last - first) / static_cast<double>(rate);
            const auto bars = seconds * setTempo() / 60. * static_cast<double>(textproj::kPPQ) / static_cast<double>(bar);
            if (std::isfinite(bars) && bars < static_cast<double>(std::numeric_limits<std::int64_t>::max()))
                return std::max<std::int64_t>(1, std::llround(bars));
        }
    }
    const auto span = to - from;
    return std::max<std::int64_t>(1, span / bar + (span % bar >= (bar + 1) / 2 ? 1 : 0));
}
bool SampleEditor::warpAsLoop(bool selection, std::int64_t bars) {
    const auto bar = panel.meter().barTicks();
    if (bar <= 0 || bars <= 0 || bars > std::numeric_limits<std::int64_t>::max() / bar) {
        panel.root.say("Enter a supported positive whole number of bars.");
        return false;
    }
    std::optional<clip_edit::WarpLoopSelection> range;
    if (selection) {
        if (!sourceRange_)
            return false;
        range = clip_edit::WarpLoopSelection{sourceRange_->first, sourceRange_->second};
    }
    if (!panel.root.commitEdit(clip_edit::prepareWarpAsLoop(panel.root.editStore(), panel.clip(), range,
                                                           bars * bar, panel.root.editRate())))
        return false;
    sourceRange_.reset();
    syncWarpDeleteCommand();
    repaint();
    return true;
}
void SampleEditor::chooseLoopLength(bool selection) {
    dismissPopups();
    auto *prompt = new juce::AlertWindow(selection ? "Warp Selection as Loop" : "Warp Sample as Loop",
                                         "Enter the loop length in bars.", juce::MessageBoxIconType::NoIcon, this);
    loopLengthPrompt_ = prompt;
    prompt->addTextEditor("bars", juce::String(static_cast<juce::int64>(suggestedLoopBars(selection))), "Bars");
    prompt->addButton("Warp", 1, juce::KeyPress(juce::KeyPress::returnKey));
    prompt->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<SampleEditor> safe(this);
    juce::Component::SafePointer<juce::AlertWindow> promptSafe(prompt);
    const auto *store = &panel.root.editStore();
    prompt->enterModalState(true, juce::ModalCallbackFunction::create(
        [safe, promptSafe, store, selection, clip = panel.clip(), generation = panel.root.generation(),
         range = sourceRange_](int choice) {
            if (choice != 1 || !safe || !promptSafe || store != &safe->panel.root.editStore() ||
                safe->panel.clip() != clip || safe->panel.root.generation() != generation || safe->sourceRange_ != range)
                return;
            const auto text = promptSafe->getTextEditorContents("bars").trim().toStdString();
            std::int64_t bars = 0;
            const auto *end = text.data() + text.size();
            const auto parsed = std::from_chars(text.data(), end, bars);
            if (parsed.ec != std::errc{} || parsed.ptr != end || bars <= 0) {
                safe->panel.root.say("Enter the loop length as a positive whole number of bars.");
                return;
            }
            safe->warpAsLoop(selection, bars);
        }), true);
}
juce::PopupMenu SampleEditor::warpContextMenu() {
    juce::PopupMenu menu;
    menu.addItem(QuantizeSource, "Quantize Audio", canQuantize());
    const auto onsets = transients();
    const bool hasTransients = onsets && !onsets->empty();
    menu.addItem(PromoteSourceTransients, "Add Warp Markers at Transients", hasTransients);
    const bool canWarp = !markers_.empty() && warpContextTick_ && *warpContextTick_ < sourceEnd_;
    const bool canInfer = canWarp && onsets && onsets->size() >= 3;
    const auto tempo = juce::String(setTempo(), 2);
    menu.addSeparator();
    if (panel.details() && panel.details()->beatOriginTicks)
        menu.addItem(SetBeatOrigin, "Set 1.1.1 Here", canWarp);
    menu.addItem(WarpSourceFromHere, "Warp From Here", canInfer);
    menu.addItem(WarpSourceStartAtTempo, "Warp From Here (Start At " + tempo + " BPM)", canInfer);
    menu.addItem(WarpSourceStraight, "Warp From Here (Straight)", canInfer);
    menu.addItem(WarpSourceSetTempo, "Warp " + tempo + " BPM From Here", canWarp);
    const auto loopLabel = [](const char *subject, std::int64_t bars) {
        return juce::String("Warp ") + subject + " as " + juce::String(static_cast<juce::int64>(bars)) +
               (bars == 1 ? " Bar Loop" : " Bars Loop");
    };
    if (const auto bars = suggestedLoopBars(false); bars > 0) {
        menu.addSeparator();
        menu.addItem(WarpWholeSampleLoop, loopLabel("Sample", bars));
        if (const auto selectedBars = suggestedLoopBars(true); selectedBars > 0)
            menu.addItem(WarpSelectionLoop, loopLabel("Selection", selectedBars));
        menu.addItem(ChooseWarpLoopLength, juce::String::fromUTF8(sourceRange_ ? "Warp Selection as a Different Loop Length…"
                                                                            : "Warp Sample as a Different Loop Length…"));
    }
    return menu;
}
bool SampleEditor::chooseWarpContextItem(int item) {
    if (item == SetBeatOrigin)
        return warpContextTick_ && !markers_.empty() && panel.details() && panel.details()->beatOriginTicks &&
               panel.root.commitEdit(clip_edit::prepareBeatOrigin(panel.root.editStore(), panel.clip(), *warpContextTick_,
                                                                  panel.root.editRate()));
    if (item == QuantizeSource)
        return command(AppCommands::Quantize);
    if (item == PromoteSourceTransients) {
        const auto onsets = transients();
        return onsets && !onsets->empty() &&
               panel.root.commitEdit(clip_edit::prepareWarpMarkersAtTransients(panel.root.editStore(), panel.clip(),
                   *onsets, panel.root.editRate()));
    }
    if (item == WarpWholeSampleLoop || item == WarpSelectionLoop) {
        const bool selection = item == WarpSelectionLoop;
        const auto bars = suggestedLoopBars(selection);
        return bars > 0 && warpAsLoop(selection, bars);
    }
    if (item == ChooseWarpLoopLength && suggestedLoopBars(sourceRange_.has_value()) > 0) {
        chooseLoopLength(sourceRange_.has_value());
        return true;
    }
    if (item < WarpSourceFromHere || item > WarpSourceSetTempo || !warpContextTick_ || markers_.empty())
        return false;
    audio::AutoWarpOptions options;
    options.detectTempoChanges = item == WarpSourceFromHere || item == WarpSourceStartAtTempo;
    options.numerator = panel.meter().numerator;
    options.denominator = panel.meter().denominator;
    if (item == WarpSourceStartAtTempo)
        options.tempoHint = setTempo();
    if (item == WarpSourceSetTempo)
        options.sourceBpm = setTempo();
    const auto onsets = item == WarpSourceSetTempo ? nullptr : transients();
    if (item != WarpSourceSetTempo && !onsets)
        return false;
    const auto frames = onsets ? std::span<const std::uint64_t>(*onsets) : std::span<const std::uint64_t>{};
    return panel.root.commitEdit(clip_edit::prepareWarpFromHere(panel.root.editStore(), panel.clip(), *warpContextTick_,
        frames, options, panel.root.editRate()));
}
bool SampleEditor::markerPressed() const noexcept {
    return drag_ == Drag::Start || drag_ == Drag::End || drag_ == Drag::Loop ||
           drag_ == Drag::LoopStart || drag_ == Drag::LoopEnd || drag_ == Drag::WarpMarker;
}
bool SampleEditor::hasMarkerDrag() const noexcept {
    const auto *clip = panel.details();
    return markerPressed() && clip != nullptr && clip->id == gestureClip_ &&
           dragGeneration_ == panel.root.committedGeneration();
}
bool SampleEditor::cancelMarkerDrag() {
    if (!markerPressed())
        return false;
    const bool active = hasMarkerDrag();
    if (active && drag_ != Drag::WarpMarker)
        markerRegionSelected_ = priorRegionSelected_;
    // Forget the press too. Another drag event or the release can still carry movement.
    drag_ = Drag::None;
    panel.root.refreshHistoryControls();
    repaint();
    return active;
}
void SampleEditor::visibilityChanged() {
    if (!isVisible()) {
        if (!cancelMarkerDrag())
            drag_ = Drag::None;
        syncWarpDeleteCommand();
    }
}
bool SampleEditor::keyPressed(const juce::KeyPress &key) {
    if (key.getKeyCode() == juce::KeyPress::escapeKey && cancelMarkerDrag())
        return true;
    if (panel.root.playComputerMidiKey(key))
        return true;
    const auto shortcut = panel.root.computerMidiShortcut(key);
    const auto *mappings = panel.root.commands().manager.getKeyMappings();
    const auto k = mappings->findCommandForKeyPress(shortcut) ? shortcut : nonLatinShortcutFallback(shortcut);
    const auto mapped = mappings->findCommandForKeyPress(k);
    // Delete belongs to the editor even with no marker selected. Honour a remapped command.
    if (mapped == AppCommands::DeleteTrack) {
        (void)deleteWarpMarker();
        return true;
    }
    const auto code = k.getKeyCode();
    const auto mods = k.getModifiers();
    if ((code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) &&
        (!mods.isAnyModifierKeyDown() || mods.getRawFlags() == juce::ModifierKeys::commandModifier))
        return warpMarkerKey(code == juce::KeyPress::rightKey, mods.isCommandDown());
    if (mapped == AppCommands::TimeZoomIn || mapped == AppCommands::TimeZoomOut ||
        mapped == AppCommands::OptimizeWidth || mapped == AppCommands::OptimizeHeight ||
        mapped == AppCommands::ZoomToSelection || mapped == AppCommands::ZoomBack ||
        mapped == AppCommands::InsertSilence || mapped == AppCommands::Quantize)
        return command(mapped);
    if (!mods.isCommandDown() && !mods.isAltDown() && (code == '+' || code == '=' || code == '-'))
        return command(code == '-' ? AppCommands::TimeZoomOut : AppCommands::TimeZoomIn);
    return false;
}
void SampleEditor::mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &w) {
    if (timeWheel(time, e, w, waveArea(), panel.root.commands().zoomOnSelection(),
                  [this] { return wheelZoomAnchor(); })) {
        panel.root.arrangement.followPaused = true;
        panel.repaint(panel.headerArea());
        repaint();
    }
}
std::optional<std::int64_t> SampleEditor::wheelZoomAnchor() const noexcept {
    if (sourceRange_)
        return std::midpoint(sourceRange_->first, sourceRange_->second);
    return insert_;
}
void SampleEditor::mouseMagnify(const juce::MouseEvent &e, float factor) {
    if (timeMagnify(time, factor, e.position.x)) {
        panel.root.arrangement.followPaused = true;
        panel.repaint(panel.headerArea());
        repaint();
    }
}
void SampleEditor::paint(juce::Graphics &g) {
    g.fillAll(look::laneAlt);
    const juce::Rectangle<int> ruler(0, 0, getWidth(), kRulerHeight);
    const auto *clip = panel.details();
    if (clip == nullptr || time.meters == nullptr) {
        g.setColour(look::band);
        g.fillRect(ruler);
        return;
    }
    const auto &meters = *time.meters;
    const BeatGrid grid(panel.beatOrigin(), panel.meter());
    ArrangementGeometry rulerTime;
    rulerTime.meters = time.meters;
    rulerTime.clipEditor = true;
    rulerTime.grid = time.grid;
    rulerTime.scale = time.scale;
    rulerTime.left = time.left + static_cast<double>(grid.padding) / textproj::kPPQ;
    const auto *node = panel.node();
    const auto *snapshot = panel.root.reader().get();
    if (node && node->audio && !node->audio->warpEnabled && snapshot && snapshot->timeRulerFormat) {
        const int format = *snapshot->timeRulerFormat;
        const int width = format ? 86 : 50;
        g.setColour(look::band);
        g.fillRect(ruler);
        g.setFont(look::font(look::fontLabel, true));
        const double first = std::max(0., sourceTicksToSeconds(time.tick(0.)));
        const double last = sourceTicksToSeconds(std::min(sourceEnd_, time.tick(getWidth())));
        double step = 1.;
        while ((last - first) / step > std::max(1, getWidth() / width))
            step *= 2.;
        for (double t = std::ceil(first / step) * step; t < last; t += step) {
            const int x = static_cast<int>(time.drawableX(sourceSecondsToTicks(t)));
            g.setColour(look::rulerLabel);
            g.fillRect(x, kRulerHeight - 9, 1, 7);
            g.setColour(look::textOnBand);
            g.drawText(juce::String(timeRulerText(t, format)), x + 4, kRulerHeight - 14, width, 13,
                       juce::Justification::centredLeft);
        }
    } else
        paintRuler(g, ruler, rulerTime, meters, grid.bars);
    g.setColour(look::field);
    g.fillRect(scrubArea());
    const auto area = waveArea();
    paintGrid(g, area, rulerTime, meters);
    if (sourceRange_) {
        const auto left = std::clamp(time.x(sourceRange_->first), 0., static_cast<double>(area.getWidth()));
        const auto right = std::clamp(time.x(sourceRange_->second), 0., static_cast<double>(area.getWidth()));
        g.setColour(look::selection.withAlpha(.65f));
        g.fillRect(static_cast<float>(left), static_cast<float>(area.getY()), static_cast<float>(right - left),
                   static_cast<float>(area.getHeight()));
    }
    const auto start = drag_ == Drag::Start ? preview_ : startMarker();
    const auto end = drag_ == Drag::End ? preview_ : endMarker();
    shadeOutside(g, area, time, {start, std::max<std::int64_t>(1, end - start), 0});
    if (clip->loopEnabled && panel.loopAvailable()) {
        const auto first = drag_ == Drag::Loop || drag_ == Drag::LoopStart ? preview_ : clip->loopStartTicks;
        const auto base = drag_ == Drag::Loop ? preview_ : clip->loopStartTicks;
        const auto last = drag_ == Drag::LoopEnd ? preview_ : base + loopLengthOf(*clip);
        const auto x = static_cast<float>(time.x(first)), right = static_cast<float>(time.x(last));
        g.setColour(look::accent.withAlpha(.55f));
        g.fillRect(x, static_cast<float>(scrubArea().getBottom() + 2), right - x, static_cast<float>(kMarkerHeight - 3));
    }
    for (const auto tick : {start, end}) {
        const auto x = static_cast<float>(time.x(tick));
        g.setColour(look::textBright.withAlpha(.55f));
        g.fillRect(x - 3.f, static_cast<float>(scrubArea().getBottom() + kMarkerHeight + 1), 7.f, static_cast<float>(kMarkerHeight - 2));
        g.fillRect(x, static_cast<float>(area.getY()), 1.f, static_cast<float>(area.getHeight()));
    }
    auto *waveforms = panel.root.arrangement.waveforms;
    if (node && node->audio && node->audio->sourceStartFrames >= 0 && node->audio->sourceLengthFrames > 0 && !markers_.empty()) {
        const auto band = warpMarkerArea();
        g.setColour(look::band);
        g.fillRect(band);
        if (waveforms) {
            const auto &audio = *node->audio;
            if (const auto onsets = waveforms->transients(audio)) {
                juce::Graphics::ScopedSaveState marks(g);
                g.reduceClipRegion(band);
                g.setColour(look::textOnBand.withAlpha(.55f));
                const auto first = static_cast<std::uint64_t>(audio.sourceStartFrames);
                const auto frames = static_cast<std::uint64_t>(audio.sourceLengthFrames);
                for (auto onset = std::ranges::lower_bound(*onsets, first); onset != onsets->end() && *onset - first < frames; ++onset) {
                    const auto frame = static_cast<std::int64_t>(*onset - first);
                    const auto right = std::ranges::upper_bound(markers_, frame, {}, &WarpMarker::sourceFrame);
                    if (right == markers_.begin() || right == markers_.end())
                        continue;
                    const auto &left = *(right - 1);
                    const auto fraction = static_cast<double>(frame - left.sourceFrame) / static_cast<double>(right->sourceFrame - left.sourceFrame);
                    const auto tick = static_cast<double>(left.tick) + fraction * static_cast<double>(right->tick - left.tick);
                    const auto displayed = audio.reverse ? static_cast<double>(markers_.back().tick) - tick : tick;
                    const auto x = static_cast<float>(time.x(std::llround(displayed)));
                    g.fillRect(x, static_cast<float>(band.getY() + 3), 2.f, 4.f);
                }
            }
        }
        for (const auto &marker : markers_) {
            const bool selected = selectedWarpFrame_ == marker.sourceFrame;
            const auto at = drag_ == Drag::WarpMarker && selected ? preview_ : reflectWarpTick(marker.tick);
            const auto x = static_cast<float>(time.x(at));
            if (x < -4.f || x > static_cast<float>(getWidth()) + 4.f)
                continue;
            g.setColour(selected || inWarpSelection(marker) ? look::band.contrasting() : look::accent);
            g.fillRect(x - 2.f, static_cast<float>(band.getY() + 1), 5.f, static_cast<float>(band.getHeight() - 2));
        }
    }
    if (node == nullptr || !node->audio || node->audio->sourceLengthFrames <= 0 || waveforms == nullptr)
        return;
    const auto peaks = waveforms->peaks(*node->audio);
    if (!peaks)
        return;
    const auto &finest = peaks->finest();
    if (finest.channels == 0 || finest.sampleRate == 0)
        return;
    juce::Graphics::ScopedSaveState state(g);
    g.reduceClipRegion(area);
    const float top = static_cast<float>(area.getY()) + 4.f, bottom = static_cast<float>(area.getBottom()) - 4.f;
    const float band = (bottom - top) / static_cast<float>(finest.channels);
    const int from = static_cast<int>(std::floor(std::clamp(time.x(0), 0., static_cast<double>(getWidth()))));
    const int to = static_cast<int>(std::ceil(std::clamp(time.x(sourceEnd_), 0., static_cast<double>(getWidth()))));
    const auto &audio = *node->audio;
    const auto origin = static_cast<double>(audio.sourceStartFrames);
    const auto endFrame = origin + static_cast<double>(audio.sourceLengthFrames);
    const auto rate = audio.warpEnabled ? static_cast<double>(finest.sampleRate)
                                        : adi::audio::pitchedSampleRate(finest.sampleRate, audio.transposeSemis);
    if (rate <= 0.)
        return;
    // H fits all channels to the same scale, leaving their relative amplitudes and the clip gain alone.
    float amplitude = 1.f;
    if (fitWaveHeight_) {
        float peak = 0.f;
        for (std::uint32_t ch = 0; ch < finest.channels; ++ch)
            if (const auto span = peakSpan(*peaks, origin, endFrame, ch))
                peak = std::max({peak, std::abs(span->minimum), std::abs(span->maximum)});
        if (peak > 0.f)
            amplitude = peak;
    }
    g.setColour(look::ink.withAlpha(node->muted ? 0.35f : 0.7f));
    for (int x = from; x < to; ++x) {
        const auto f0 = origin + frameAt(time.tick(x), rate, audio), f1 = origin + frameAt(time.tick(x + 1), rate, audio);
        const auto low = std::min(f0, f1);
        const auto high = std::min(endFrame, std::max({low + 1., f0, f1}));
        for (std::uint32_t ch = 0; ch < finest.channels; ++ch) {
            const auto span = peakSpan(*peaks, low, high, ch);
            if (!span)
                continue;
            const float mid = top + band * (static_cast<float>(ch) + .5f), half = band * .5f;
            const float y0 = mid - std::clamp(span->maximum / amplitude, -1.f, 1.f) * half,
                        y1 = mid - std::clamp(span->minimum / amplitude, -1.f, 1.f) * half;
            g.fillRect(static_cast<float>(x), y0, 1.f, std::max(1.f, y1 - y0));
        }
    }
    if (insert_) {
        g.setColour(look::accent);
        g.fillRect(static_cast<float>(time.x(*insert_)), static_cast<float>(area.getY()), 1.f,
                   static_cast<float>(area.getHeight()));
    }
}

// ---------------------------------------------------------------------------------------------
class ClipViewPanel::FieldSlider final : public ValueSlider {
  public:
    FieldSlider(ClipViewPanel &owner, Field field) : owner_(owner), field_(field) {
        // The panel paints the readout in its existing layout. The slider's axis is relative
        // because a bar, beat, second or denominator has a different unit at each pointer part.
        setSliderStyle(field == Field::Gain ? RotaryHorizontalVerticalDrag : LinearVertical);
        setTextBoxStyle(NoTextBox, false, 0, 0);
        setRange(-2048., 2048., 0.);
        setMouseDragSensitivity(16384);
        setSliderSnapsToMousePosition(false);
        setScrollWheelEnabled(false);
        enableValueEdits(0., 1.);
        setTypedEntryOnClick(true);
        setTitle("Clip value");
        setInputSettingsSource([this]() -> const settings::AppSettings & { return owner_.root.commandSettings(); });
        beforeValueKey = [this](const juce::KeyPress &) {
            if (clipAtPress_ != owner_.clip())
                pendingTenths_ = 0;
            clipAtPress_ = owner_.clip();
            boundsAtPress_ = getBounds();
            return false;
        };
        onValueEntry = [this](juce::juce_wchar first) {
            if (isVisible() && owner_.details() && owner_.clip() == clipAtPress_ && getBounds() == boundsAtPress_)
                owner_.openEditor(field_, part_, first);
        };
        onValueReset = [this] {
            pendingTenths_ = 0;
            owner_.resetField(field_);
            return true;
        };
        onValueStep = [this](double step) {
            if (owner_.details() && owner_.fieldEnabled(field_))
                stepBy(part_, step);
            return true;
        };
        enableDragEscape();
        onDragStart = [this] {
            if (isDiscreteEdit())
                return;
            owner_.pressed_ = field_;
            owner_.pressPart_ = part_;
        };
        onValueChange = [this] {
            if (!owner_.details() || owner_.clip() != clipAtPress_ || owner_.pressed_ != field_)
                return;
            owner_.previewFieldDrag(getValue());
        };
        onDragEnd = [this] {
            if (isDiscreteEdit() || owner_.pressed_ != field_)
                return;
            const auto shared = owner_.sharedDragValue_;
            const double delta = owner_.dragAmount_;
            owner_.cancelFieldDrag();
            if (!isCancellingDrag() && owner_.details() && owner_.clip() == clipAtPress_ && owner_.fieldEnabled(field_)) {
                if (shared && field_ == Field::Gain)
                    owner_.setGain(*shared);
                else if (shared)
                    owner_.setPitch(field_, static_cast<int>(*shared), false, true);
                else if (delta != 0. && (takesFractions() || std::abs(delta) >= 1.))
                    owner_.adjustField(field_, part_, takesFractions() ? delta : static_cast<int>(delta));
            }
            owner_.repaint();
        };
    }

    void paint(juce::Graphics &) override {}
    juce::String getTextFromValue(double) override {
        return owner_.details() ? owner_.fieldText(field_) : juce::String{};
    }
    void mouseDown(const juce::MouseEvent &e) override {
        if (!e.mods.isPopupMenu() && e.mods.isLeftButtonDown()) {
            owner_.closeEditor();
            owner_.cancelFieldDrag();
            clipAtPress_ = owner_.clip();
            boundsAtPress_ = getBounds();
            part_ = owner_.fieldPart(field_, owner_.getLocalPoint(this, e.getPosition()).x);
            pendingTenths_ = 0;
            setValue(0., juce::dontSendNotification);
        }
        ValueSlider::mouseDown(e);
    }
    void mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &wheel) override {
        owner_.mouseWheelMove(e.getEventRelativeTo(&owner_), wheel);
    }
    void stepBy(int part, double step) {
        if (takesFractions()) {
            pendingTenths_ = 0;
            owner_.adjustField(field_, part, step);
            return;
        }
        // These fields store whole steps. Keep the fraction so ten fine steps
        // equal one ordinary step instead of rounding each key press up.
        if (std::abs(step) >= 1.)
            pendingTenths_ = 0;
        pendingTenths_ += juce::roundToInt(step * 10.);
        const int whole = pendingTenths_ / 10;
        pendingTenths_ %= 10;
        if (whole != 0)
            owner_.adjustField(field_, part, whole);
    }

  private:
    bool takesFractions() const noexcept {
        if (field_ == Field::Gain || field_ == Field::SourceTempo)
            return true;
        const auto control = owner_.warpControl(field_);
        return control && !control->wholeSteps;
    }
    ClipViewPanel &owner_;
    Field field_;
    std::int64_t clipAtPress_ = 0;
    juce::Rectangle<int> boundsAtPress_;
    int part_ = 0;
    int pendingTenths_ = 0;
};

ClipViewPanel::ClipViewPanel(AdiRootComponent &r) : root(r), notes(*this), sample(*this), envelopes(*this), audioEnvelopes(*this) {
    setTitle("Clip View");
    setMouseClickGrabsKeyboardFocus(false);
    setOpaque(true);
    labels_.reserve(24); // Holds the audio panel's labels through its first paint.
    addChildComponent(notes);
    addChildComponent(sample);
    addChildComponent(envelopes);
    addChildComponent(audioEnvelopes);
    addChildComponent(grooveSwap_);
    addChildComponent(grooveCommit_);
    grooveSwap_.setTooltip("Hot-Swap Groove");
    grooveSwap_.onClick = [this] { root.grooves.swap(0,clip_); };
    grooveCommit_.setTooltip("Commit Groove");
    grooveCommit_.onClick = [this] { if (finishTool()) root.grooves.commit(clip_); };
    addChildComponent(grooveChooser_);
    grooveChooser_.setTitle("Clip Groove");
    grooveChooser_.setTooltip("Choose a groove from the Groove Pool.");
    grooveChooser_.onChange = [this] {
        const auto index = static_cast<std::size_t>(grooveChooser_.getSelectedItemIndex());
        if (index < grooveIds_.size() && !pickGroove(clip_, grooveIds_[index])) refreshGrooveChooser();
    };
    addChildComponent(envelopesTab_);
    envelopesTab_.setTitle("Clip Envelopes");
    envelopesTab_.setTooltip("Switch between the clip and its envelopes.");
    envelopesTab_.onClick = [this] { showEnvelopes(!envelopesShown()); };
    for (std::size_t i = 1; i < valueFields_.size(); ++i) {
        const auto field = static_cast<Field>(i);
        if (field != Field::Name) {
            valueFields_[i] = std::make_unique<FieldSlider>(*this, field);
            addChildComponent(*valueFields_[i]);
        }
    }
    // One editor for whichever field is typed into: Enter keeps the value, Esc and a click
    // elsewhere leave the field as it was.
    addChildComponent(editor_);
    editor_.setFont(look::font(look::fontLabel));
    editor_.setJustification(juce::Justification::centredRight);
    editor_.setIndents(2, 0);
    editor_.setBorder({});
    editor_.setColour(juce::TextEditor::backgroundColourId, look::inputBack);
    editor_.setColour(juce::TextEditor::textColourId, look::text);
    editor_.setColour(juce::TextEditor::outlineColourId, look::outline);
    editor_.setColour(juce::TextEditor::focusedOutlineColourId, look::outline);
    editor_.setTitle("Clip field");
    editor_.onReturnKey = [this] {
        const auto field = editing_;
        const auto text = editor_.getText();
        // SC-208: an untouched asterisk means the clips differ. Enter leaves each its own value.
        const bool untouched = text == "*" && editorReading_ == "*";
        closeEditor();
        if (field != Field::None) {
            if (!untouched)
                typeField(field, text);
            if (const auto &slider = valueFields_[static_cast<std::size_t>(field)])
                focusIfShowing(*slider);
        }
    };
    editor_.onEscapeKey = [this] {
        const auto field = editing_;
        closeEditor();
        if (const auto &slider = valueFields_[static_cast<std::size_t>(field)])
            focusIfShowing(*slider);
    };
    editor_.onFocusLost = [this] { closeEditor(); };
}
ClipViewPanel::~ClipViewPanel() {
    dismissPopups();
}
void ClipViewPanel::dismissPopups() {
    sample.dismissPopups();
    if (auto *dialog = quantizeDialog_.getComponent()) {
        quantizeDialog_ = nullptr;
        dialog->setLookAndFeel(nullptr);
        delete dialog;
    }
}

void ClipViewPanel::focusPanel() {
    // Navigate can focus the panel itself for its title menu. Tab visits the controls and editor.
    const SafePointer<ClipViewPanel> safe(this);
    setWantsKeyboardFocus(true);
    focusIfShowing(*this);
    if (safe)
        safe->setWantsKeyboardFocus(false);
}

const engine::ClipDetails* ClipViewPanel::details() const noexcept {
    if (midiTools_ && midiTools_->image()) return midiTools_->image();
    return details_ ? &*details_ : nullptr;
}
bool ClipViewPanel::hasToolPreview() const noexcept {
    return midiTools_ && midiTools_->image();
}
void ClipViewPanel::cancelDrags() {
    cancelFieldDrag();
    notes.cancelDrags();
    sample.cancelDrags();
    envelopes.cancelGesture();
    audioEnvelopes.cancelDrag();
}
void ClipViewPanel::cancelTool() {
    if (midiTools_) midiTools_->cancel();
}
bool ClipViewPanel::finishTool() {
    return !midiTools_ || midiTools_->finish();
}
juce::Rectangle<int> ClipViewPanel::midiToolBox() const noexcept {
    if (toolsTab_ < 3 || toolsArea().isEmpty()) return {};
    return toolsArea().withTrimmedTop(2 * kTitleHeight).reduced(6, 5).withHeight(196);
}
void ClipViewPanel::layoutValueFields() {
    if (toolViewport_) {
        const auto box = midiToolBox();
        const auto view = box.getIntersection(panelsVertical() ? columnArea() : getLocalBounds());
        toolViewport_->setVisible(!view.isEmpty());
        if (!view.isEmpty()) {
            toolViewport_->setBounds(view);
            midiTools_->setSize(box.getWidth() - (view.getHeight() < box.getHeight() ? 9 : 0), box.getHeight());
            if (panelsVertical()) toolViewport_->setViewPosition(0, view.getY() - box.getY());
        }
    }
    for (std::size_t i = 1; i < valueFields_.size(); ++i)
        if (const auto &slider = valueFields_[i]) {
            const auto field = static_cast<Field>(i);
            auto bounds = details_ && fieldEnabled(field) ? fieldBox(field).getIntersection(getLocalBounds())
                                                          : juce::Rectangle<int>{};
            if (const auto column = columnArea(); !column.isEmpty() && bounds.getRight() <= column.getRight())
                bounds = bounds.getIntersection(column);
            slider->setBounds(bounds);
            slider->setVisible(!bounds.isEmpty());
        }
}
void ClipViewPanel::cancelFieldDrag() {
    sharedDragValue_.reset();
    pressed_ = Field::None;
    dragged_ = false;
    dragSteps_ = 0;
    dragAmount_ = 0.;
}
int ClipViewPanel::fieldPart(Field field, int x) const noexcept {
    const auto box = fieldBox(field);
    return field == Field::Signature ? (x < box.getCentreX() ? 0 : 1)
                                     : std::clamp((x - box.getX()) * 3 / std::max(1, box.getWidth()), 0, 2);
}
juce::Rectangle<int> ClipViewPanel::titleArea() const noexcept {
    // Folded, the title is the whole strip.
    return panelsFolded_ ? juce::Rectangle<int>(0, 0, kFoldedWidth, getHeight())
                         : juce::Rectangle<int>(0, 0, panelsVertical() ? kToolsWidth : kPanelWidth, kTitleHeight);
}
void ClipViewPanel::arrange(Panels to) {
    if (to == arrangement_)
        return;
    arrangement_ = to;
    resized();
    repaint();
    keepSettings();
}
juce::Rectangle<int> ClipViewPanel::panelsEdge() const noexcept {
    // A few pixels about the line between the panels and the editor.
    return !details_ || !midi() || panelsFolded_ ? juce::Rectangle<int>() : juce::Rectangle<int>(panelWidth() - 3, 0, 5, getHeight());
}
void ClipViewPanel::mouseMove(const juce::MouseEvent &e) {
    const auto at = e.getPosition();
    setMouseCursor(panelsEdge().contains(at) ? juce::MouseCursor::LeftRightResizeCursor
                   : others_.empty() && sampleNameBox().contains(at) ? juce::MouseCursor::PointingHandCursor
                                                  : juce::MouseCursor::NormalCursor);
}
void ClipViewPanel::foldPanels(bool fold) {
    if (fold == panelsFolded_)
        return;
    if (fold && !finishTool())
        return;
    panelsFolded_ = fold;
    closeEditor();
    resized();
    repaint();
    keepSettings();
}
void ClipViewPanel::mouseDoubleClick(const juce::MouseEvent &e) {
    if (details_ && titleArea().contains(e.getPosition()) && !activatorArea().expanded(2).contains(e.getPosition()))
        foldPanels(!panelsFolded_);
}
juce::Rectangle<int> ClipViewPanel::activatorArea() const noexcept { return {4, 3, 11, 11}; }
juce::Rectangle<int> ClipViewPanel::mainArea() const noexcept {
    if (panelsFolded_)
        return {};
    if (panelsVertical())
        return {0, kTitleHeight - columnScroll(), kToolsWidth, kMainHeight + programHeight()};
    return {0, kTitleHeight, kPanelWidth, std::max(0, getHeight() - kTitleHeight)};
}
juce::Rectangle<int> ClipViewPanel::headerArea() const noexcept {
    return {panelWidth() + 1, 0, std::max(0, getWidth() - panelWidth() - 1), kHeaderHeight};
}
juce::Rectangle<int> ClipViewPanel::foldBox() const noexcept {
    const auto header = headerArea();
    return midi() ? juce::Rectangle<int>(header.getX() + 6, header.getY() + 2, 36, 13) : juce::Rectangle<int>();
}
juce::Rectangle<int> ClipViewPanel::drawBox() const noexcept {
    const auto fold = foldBox();
    return fold.isEmpty() ? fold : fold.withX(fold.getRight() + 4);
}
juce::Rectangle<int> ClipViewPanel::trimBox() const noexcept {
    const auto draw = drawBox();
    return draw.isEmpty() ? draw : draw.withX(draw.getRight() + 4);
}
juce::Rectangle<int> ClipViewPanel::editorArea() const noexcept {
    return {panelWidth() + 1, kHeaderHeight, std::max(0, getWidth() - panelWidth() - 1),
            std::max(0, getHeight() - kHeaderHeight)};
}
// ---- Find and Select Notes (manual 10.5.3) -----------------------------------------------------
juce::Rectangle<int> ClipViewPanel::filterArea() const noexcept {
    const auto area = editorArea();
    return midi() && filtersShown_ && !envelopesShown() ? area.withHeight(std::min(kStripHeight, area.getHeight())) : juce::Rectangle<int>();
}
juce::Rectangle<int> ClipViewPanel::findBox() const noexcept {
    const auto scale = scaleFoldSlot();
    return scale.isEmpty() ? scale : scale.withX(scale.getRight() + highlightWidth() + 2 * kScaleHeaderGap).withWidth(34);
}
void ClipViewPanel::selectorDrag(double clipShare, int downBy) {
    if (!details_)
        return;
    auto &time = midi() ? notes.time : sample.time;
    const int width = midi() ? notes.notesArea().getWidth() : sample.getWidth();
    time.left = std::max(time.minLeft, time.left + clipShare * static_cast<double>(details_->lengthTicks.value_or(0)) / textproj::kPPQ);
    if (downBy != 0)
        time.zoom(std::pow(1.012, static_cast<double>(downBy)), width / 2.);
    // A scroll of the user's pauses Follow, as in the editor itself.
    root.arrangement.followPaused = true;
    notes.repaint();
    sample.repaint();
    repaint();
}
std::pair<std::int64_t, std::int64_t> ClipViewPanel::shownSpan() const noexcept {
    const auto &time = midi() ? notes.time : sample.time;
    const int width = midi() ? notes.notesArea().getWidth() : sample.getWidth();
    return {time.tick(0.), time.tick(static_cast<double>(std::max(0, width)))};
}
void ClipViewPanel::applyState(const WindowState &state) {
    notes.time.grid = {state.noteGridSnap, state.noteGridFixed, state.noteGridTriplet, state.noteGridNarrow, state.noteGridFixedQuarters};
    notes.highlightScale = state.highlightScale;
    notes.setLaneHeight(state.noteLaneHeight);
    notes.spelling = static_cast<NoteSpelling>(std::clamp(state.noteSpelling, 0, 4));
    panelsFolded_ = state.clipPanelsFolded;
    arrangement_ = static_cast<Panels>(std::clamp(state.clipPanelsArrangement, 0, 2));
    notes.noteColours = static_cast<NoteEditor::NoteColours>(std::clamp(state.noteColours, 0, 4));
    quantizeValue_ = static_cast<std::size_t>(std::clamp(state.quantizeValue, 0, static_cast<int>(kQuantizeValues.size()) - 1));
    quantizeAmount = state.quantizeAmount;
    quantizeSwing = state.quantizeSwing;
    quantizeStarts = state.quantizeStarts;
    quantizeEnds = state.quantizeEnds;
}
void ClipViewPanel::keepSettings() {
    auto &state = root.state();
    const auto &grid = notes.time.grid;
    state.noteGridSnap = grid.snap;
    state.noteGridFixed = grid.fixed;
    state.noteGridTriplet = grid.triplet;
    state.noteGridNarrow = grid.narrow;
    state.noteGridFixedQuarters = grid.fixedQuarters;
    state.highlightScale = notes.highlightScale;
    state.noteLaneHeight = notes.laneHeight();
    state.noteSpelling = static_cast<int>(notes.spelling);
    state.clipPanelsFolded = panelsFolded_;
    state.clipPanelsArrangement = static_cast<int>(arrangement_);
    state.noteColours = static_cast<int>(notes.noteColours);
    state.quantizeValue = static_cast<int>(quantizeValue_);
    state.quantizeAmount = quantizeAmount;
    state.quantizeSwing = quantizeSwing;
    state.quantizeStarts = quantizeStarts;
    state.quantizeEnds = quantizeEnds;
    root.persist();
}
juce::Rectangle<int> ClipViewPanel::gridBox() const noexcept {
    return midi() ? headerArea().reduced(4, 2).removeFromRight(44) : juce::Rectangle<int>();
}
juce::PopupMenu ClipViewPanel::gridMenu(int idOffset) const {
    using Geometry = ArrangementGeometry;
    const auto &grid = notes.time.grid;
    juce::PopupMenu menu, adaptive, fixed;
    for (std::size_t i = 0; i < Geometry::kAdaptiveNames.size(); ++i)
        adaptive.addItem(idOffset + static_cast<int>(i) + 1, Geometry::kAdaptiveNames[i], true,
                         !grid.fixed && grid.narrow == static_cast<int>(i) - Geometry::kGridNarrowest);
    int id = idOffset + 10;
    for (double quarters = Geometry::kWidestGrid; quarters >= Geometry::kFinestGrid; quarters /= 2)
        fixed.addItem(id++, gridLabel(quarters, false), true, grid.fixed && grid.fixedQuarters == quarters);
    menu.addSubMenu("Adaptive Grid", adaptive);
    menu.addSubMenu("Fixed Grid", fixed);
    menu.addItem(idOffset + 30, "Triplet Grid", true, grid.triplet);
    menu.addItem(idOffset + 31, "Snap to Grid", true, grid.snap);
    return menu;
}
bool ClipViewPanel::chooseGrid(int item) {
    using Geometry = ArrangementGeometry;
    auto &grid = notes.time.grid;
    if (item >= 1 && item <= static_cast<int>(Geometry::kAdaptiveNames.size())) {
        grid.fixed = false;
        grid.narrow = item - 1 - Geometry::kGridNarrowest;
    } else if (item >= 10 && item < 30) {
        double quarters = Geometry::kWidestGrid;
        for (int i = 10; i < item; ++i)
            quarters /= 2;
        if (quarters < Geometry::kFinestGrid)
            return false;
        grid.fixed = true;
        grid.fixedQuarters = quarters;
    } else if (item == 30) {
        grid.triplet = !grid.triplet;
    } else if (item == 31) {
        grid.snap = !grid.snap;
    } else {
        return false;
    }
    notes.repaint();
    repaint();
    keepSettings();
    return true;
}
juce::Rectangle<int> ClipViewPanel::coloursBox() const noexcept {
    const auto find = findBox();
    return find.isEmpty() ? find : find.withX(find.getRight() + 4).withWidth(62);
}
juce::PopupMenu ClipViewPanel::coloursMenu() const {
    juce::PopupMenu menu;
    for (std::size_t i = 0; i < NoteEditor::kNoteColourNames.size(); ++i)
        menu.addItem(static_cast<int>(i) + 1, NoteEditor::kNoteColourNames[i], true, static_cast<std::size_t>(notes.noteColours) == i);
    return menu;
}
bool ClipViewPanel::chooseColours(int item) {
    if (item < 1 || item > static_cast<int>(NoteEditor::kNoteColourNames.size()))
        return false;
    notes.noteColours = static_cast<NoteEditor::NoteColours>(item - 1);
    notes.repaint();
    repaint();
    keepSettings();
    return true;
}
juce::Rectangle<int> ClipViewPanel::filterChooserBox() const noexcept {
    const auto bar = filterArea();
    return bar.isEmpty() ? bar : juce::Rectangle<int>(bar.getX() + 6, bar.getY() + 3, 84, 13);
}
juce::Rectangle<int> ClipViewPanel::filterInvertBox() const noexcept {
    const auto bar = filterArea();
    return bar.isEmpty() ? bar : juce::Rectangle<int>(bar.getRight() - 98, bar.getY() + 3, 44, 13);
}
juce::Rectangle<int> ClipViewPanel::filterSelectBox() const noexcept {
    const auto bar = filterArea();
    return bar.isEmpty() ? bar : juce::Rectangle<int>(bar.getRight() - 50, bar.getY() + 3, 44, 13);
}
int ClipViewPanel::filterFieldCount() const noexcept {
    switch (filter_) {
    case NoteFilter::Time:
        return 3;
    case NoteFilter::Chance:
    case NoteFilter::Count:
    case NoteFilter::Duration:
    case NoteFilter::Velocity:
        return 2;
    default:
        return 0;
    }
}
const char *ClipViewPanel::filterFieldName(int slot) const noexcept {
    if (filter_ == NoteFilter::Time)
        return slot == 0 ? "Start" : slot == 1 ? "Length" : "Repeat";
    if (filter_ == NoteFilter::Count)
        return slot == 0 ? "Every" : "Offset";
    return slot == 0 ? "Min" : "Max";
}
int ClipViewPanel::filterToggleCount() const noexcept {
    return filter_ == NoteFilter::Pitch ? 12 : filter_ == NoteFilter::Condition ? 3 : filter_ == NoteFilter::Count || filter_ == NoteFilter::Scale ? 1 : 0;
}
const char *ClipViewPanel::filterToggleName(int index) const noexcept {
    static constexpr const char *kClasses[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (filter_ == NoteFilter::Pitch)
        return kClasses[std::clamp(index, 0, 11)];
    if (filter_ == NoteFilter::Condition)
        return index == 0 ? "Active" : index == 1 ? "Chance" : "Deviation";
    return filter_ == NoteFilter::Count ? "Quantized" : "Clip Scale";
}
juce::Rectangle<int> ClipViewPanel::filterToggleBox(int index) const noexcept {
    const auto chooser = filterChooserBox();
    if (chooser.isEmpty() || index < 0 || index >= filterToggleCount())
        return {};
    const int left = chooser.getRight() + 8 + filterFieldCount() * 92;
    const int width = filter_ == NoteFilter::Pitch ? 22 : filter_ == NoteFilter::Condition ? 58 : 66;
    return {left + index * (width + 2), chooser.getY(), width, chooser.getHeight()};
}
bool ClipViewPanel::filterToggle(int index) const noexcept {
    switch (filter_) {
    case NoteFilter::Pitch:
        return ((filters.pitches >> index) & 1) != 0;
    case NoteFilter::Condition:
        return index == 0 ? filters.conditionActive : index == 1 ? filters.conditionChance : filters.conditionDeviation;
    case NoteFilter::Count:
        return filters.quantized;
    case NoteFilter::Scale:
        return filters.useClipScale;
    default:
        return false;
    }
}
bool ClipViewPanel::clickFilterToggle(int index) {
    if (index < 0 || index >= filterToggleCount())
        return false;
    switch (filter_) {
    case NoteFilter::Pitch:
        filters.pitches ^= 1 << index;
        break;
    case NoteFilter::Condition:
        (index == 0 ? filters.conditionActive : index == 1 ? filters.conditionChance : filters.conditionDeviation) = !filterToggle(index);
        break;
    case NoteFilter::Count:
        filters.quantized = !filters.quantized;
        break;
    case NoteFilter::Scale:
        filters.useClipScale = !filters.useClipScale;
        break;
    default:
        break;
    }
    return applyFilter();
}
void ClipViewPanel::showFilters(bool show) {
    filtersShown_ = show && midi();
    if (!filtersShown_)
        filters.clear();
    closeEditor();
    resized();
    repaint();
}
void ClipViewPanel::clearFilters() {
    if (!filters.any())
        return;
    filters.clear();
    repaint();
}
juce::PopupMenu ClipViewPanel::filterMenu() const {
    juce::PopupMenu menu;
    for (std::size_t i = 0; i < kNoteFilterCount; ++i)
        // An applied filter has a dot beside its name.
        menu.addItem(static_cast<int>(i) + 1, juce::String(kNoteFilterNames[i]) + (filters.applied[i] ? juce::String::fromUTF8("  \xe2\x97\x8f") : juce::String()),
                     true, static_cast<std::size_t>(filter_) == i);
    return menu;
}
bool ClipViewPanel::chooseFilter(int item) {
    if (item < 1 || item > static_cast<int>(kNoteFilterCount))
        return false;
    filter_ = static_cast<NoteFilter>(item - 1);
    closeEditor();
    layoutValueFields();
    repaint();
    return true;
}
bool ClipViewPanel::toggleFilterInvert() {
    const auto at = static_cast<std::size_t>(filter_);
    filters.invert[at] = !filters.invert[at];
    return applyFilter();
}
bool ClipViewPanel::applyFilter() {
    if (!details_ || !midi() || !finishTool() || !details_ || !midi())
        return false;
    // The bar's whole beats and sixteenths, in the clip's ticks; beats count from the clip's Start.
    filters.timeStart = details_->startMarkerTicks + static_cast<std::int64_t>(filterTimeStart) * textproj::kPPQ;
    filters.timeLength = static_cast<std::int64_t>(filterTimeLength) * textproj::kPPQ;
    filters.timeRepeat = static_cast<std::int64_t>(filterTimeRepeat) * textproj::kPPQ;
    filters.durationMin = static_cast<std::int64_t>(filterDurationMin) * textproj::kPPQ / 4;
    filters.durationMax = static_cast<std::int64_t>(filterDurationMax) * textproj::kPPQ / 4;
    filters.applied[static_cast<std::size_t>(filter_)] = true;
    notes.select(findNotes(*details_, filters, notes.gridTicks(), ClipWindow::of(*details_).toSource(0)));
    repaint();
    return true;
}
// ---- The Quantize settings (manual 10.5.11) ----------------------------------------------------
juce::Rectangle<int> ClipViewPanel::quantizeChooserBox() const noexcept {
    const auto button = toolBox(Tool::Quantize);
    if (button.isEmpty())
        return {};
    return button.withX(button.getRight() + 6);
}
juce::Rectangle<int> ClipViewPanel::quantizeStartBox() const noexcept {
    const auto button = toolBox(Tool::Quantize);
    return button.isEmpty() ? button : button.withY(button.getY() + kToolRow);
}
juce::Rectangle<int> ClipViewPanel::quantizeEndBox() const noexcept {
    const auto start = quantizeStartBox();
    return start.isEmpty() ? start : start.withX(start.getRight() + 6);
}
juce::PopupMenu ClipViewPanel::quantizeMenu() const {
    juce::PopupMenu menu;
    for (std::size_t i = 0; i < kQuantizeValues.size(); ++i)
        menu.addItem(static_cast<int>(i) + 1, kQuantizeValues[i].name, true, i == quantizeValue_);
    return menu;
}
bool ClipViewPanel::chooseQuantize(int item) {
    if (item < 1 || item > static_cast<int>(kQuantizeValues.size()))
        return false;
    quantizeValue_ = static_cast<std::size_t>(item - 1);
    repaint();
    keepSettings();
    return true;
}
std::int64_t ClipViewPanel::quantizeGrid(bool arrangementGrid) const noexcept {
    const auto fixed = kQuantizeValues[quantizeValue_].ticks;
    if (fixed > 0)
        return fixed;
    return arrangementGrid ? std::llround(root.arrangement.geometry.gridQuarters() * textproj::kPPQ) : notes.gridTicks();
}
QuantizeSettings ClipViewPanel::quantizeSettings() const noexcept {
    QuantizeSettings s;
    s.strength = std::clamp(quantizeAmount, 0, 100) * 100;
    s.swing = std::clamp(quantizeSwing, 0, 100) * 100;
    s.starts = quantizeStarts;
    s.ends = quantizeEnds;
    s.alternateGridTicks = kQuantizeValues[quantizeValue_].alternateTicks;
    return s;
}
namespace {
class QuantizeDialogContent final : public juce::Component {
  public:
    using Apply = std::function<void(int, bool, bool, int)>;
    QuantizeDialogContent(int selected, bool adjustStart, bool adjustEnd, int strength,
                          const settings::AppSettings &settings, Apply apply) {
        gridLabel_.setText("Quantize To", juce::dontSendNotification);
        grid_.setTitle("Quantize To");
        for (std::size_t i = 0; i < ClipViewPanel::kQuantizeValues.size(); ++i)
            grid_.addItem(ClipViewPanel::kQuantizeValues[i].name, static_cast<int>(i) + 1);
        grid_.setSelectedId(selected, juce::dontSendNotification);
        adjustLabel_.setText("Adjust Note", juce::dontSendNotification);
        start_.setTitle("Adjust Note Start");
        end_.setTitle("Adjust Note End");
        start_.setToggleState(adjustStart, juce::dontSendNotification);
        end_.setToggleState(adjustEnd, juce::dontSendNotification);
        amountLabel_.setText("Amount", juce::dontSendNotification);
        amount_.setTitle("Amount");
        amount_.setSliderStyle(juce::Slider::LinearHorizontal);
        setSliderRange(amount_, 0, 100, .1);
        amount_.textFromValueFunction = [](double strengthValue) {
            return juce::String(strengthValue, strengthValue == std::floor(strengthValue) ? 0 : 1);
        };
        amount_.setTextValueSuffix("%");
        amount_.setValue(strength, juce::dontSendNotification);
        amount_.setTextBoxStyle(juce::Slider::TextBoxRight, true, 54, 22);
        amount_.enableValueEdits(100., 1.);
        amount_.applyInputSettings(settings);
        amount_.valueFromTextFunction = [this](const juce::String &entered) {
            const auto text = entered.trim().trimCharactersAtEnd("%").trimEnd().toStdString();
            return decimal::parseEntry(text).value_or(amount_.getValue());
        };
        amount_.valueEntryBounds = [this] {
            return amount_.getLocalBounds().removeFromRight(54).withSizeKeepingCentre(54, 22);
        };
        for (auto *child : std::initializer_list<juce::Component *>{&gridLabel_, &grid_, &adjustLabel_, &start_, &end_,
                                                                   &amountLabel_, &amount_, &cancel_, &ok_})
            addAndMakeVisible(child);
        cancel_.onClick = [this] { close(); };
        ok_.onClick = [this, apply = std::move(apply)] {
            apply(grid_.getSelectedId(), start_.getToggleState(), end_.getToggleState(), juce::roundToInt(amount_.getValue()));
            close();
        };
        ok_.addShortcut(juce::KeyPress(juce::KeyPress::returnKey));
        setSize(340, 156);
    }
    void resized() override {
        gridLabel_.setBounds(12, 12, 104, 24);
        grid_.setBounds(124, 12, 204, 24);
        adjustLabel_.setBounds(12, 45, 104, 24);
        start_.setBounds(124, 45, 92, 24);
        end_.setBounds(222, 45, 92, 24);
        amountLabel_.setBounds(12, 78, 104, 24);
        amount_.setBounds(124, 78, 204, 24);
        cancel_.setBounds(180, 120, 68, 24);
        ok_.setBounds(260, 120, 68, 24);
    }
  private:
    void close() {
        if (auto *dialog = findParentComponentOfClass<juce::DialogWindow>())
            dialog->closeButtonPressed();
    }
    juce::Label gridLabel_, adjustLabel_, amountLabel_;
    juce::ComboBox grid_;
    juce::ToggleButton start_{"Start"}, end_{"End"};
    ValueSlider amount_;
    juce::TextButton cancel_{"Cancel"}, ok_{"OK"};
};
} // namespace
bool ClipViewPanel::showQuantizeSettings(std::function<bool(QuantizeSettings)> apply) {
    if (!onQuantizeSettings && !root.getPeer())
        return false;
    if (auto *existing = quantizeDialog_.getComponent()) {
        quantizeDialog_ = nullptr;
        existing->setLookAndFeel(nullptr);
        delete existing;
    }
    const auto *store = &root.editStore();
    auto content = std::make_unique<QuantizeDialogContent>(static_cast<int>(quantizeValue_) + 1, quantizeStarts,
        quantizeEnds, quantizeAmount, root.commandSettings(), [safe = SafePointer<ClipViewPanel>(this), store, apply = std::move(apply)](
            int grid, bool starts, bool ends, int amount) {
        if (safe == nullptr || store != &safe->root.editStore())
            return;
        safe->quantizeStarts = starts;
        safe->quantizeEnds = ends;
        safe->quantizeAmount = amount;
        safe->chooseQuantize(grid);
        if (!safe->finishTool())
            return;
        // Swing belongs to Functions. The dialog has no Swing control.
        auto settings = safe->quantizeSettings();
        settings.swing = 0;
        if (apply)
            apply(settings);
        else
            safe->notes.quantize(settings);
    });
    if (onQuantizeSettings) {
        onQuantizeSettings(std::move(content));
    } else {
        juce::DialogWindow::LaunchOptions options;
        options.dialogTitle = "Quantize Settings";
        options.content.setOwned(content.release());
        options.componentToCentreAround = root.getTopLevelComponent();
        options.associatedComponent = root.getTopLevelComponent();
        options.escapeKeyTriggersCloseButton = true;
        options.useNativeTitleBar = true;
        options.resizable = false;
        if (auto *dialog = options.launchAsync()) {
            dialog->setLookAndFeel(&look::liveLook());
            quantizeDialog_ = dialog;
        }
    }
    return true;
}
juce::Rectangle<int> ClipViewPanel::velocityStripArea() const noexcept {
    const auto area = editorArea();
    return midi() && !envelopesShown() && area.getHeight() >= 140 ? area.withTop(area.getBottom() - (notes.chanceLane_ ? 2 : 1)*kStripHeight) : juce::Rectangle<int>();
}
juce::Rectangle<int> ClipViewPanel::randomizeBox() const noexcept {
    const auto strip = velocityStripArea();
    return strip.isEmpty() ? strip : juce::Rectangle<int>(strip.getX() + 40, strip.getY() + 3, 62, 13);
}
juce::Rectangle<int> ClipViewPanel::laneSelectorBox() const noexcept {
    const auto strip = velocityStripArea();
    return strip.isEmpty() ? strip : juce::Rectangle<int>(strip.getX()+21,strip.getY()+3,15,13);
}
juce::Rectangle<int> ClipViewPanel::chanceControl(int item) const noexcept {
    const auto button = randomizeBox().translated(0,kStripHeight);
    if (!notes.chanceLane_ || button.isEmpty()) return {};
    if (!item) return button;
    if (!details_ || !details_->variationsAvailable) return {};
    const auto box = button.translated(112+66*(item-NoteEditor::kPlayAll),0);
    return velocityStripArea().contains(box) ? box : juce::Rectangle<int>();
}
bool ClipViewPanel::randomizeChance() {
    if (!details_ || !midi() || !finishTool())
        return false;
    return notes.applyAcross([this](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
        NoteEdit edit;
        edit.refusal = note_edits_detail::closed(of);
        if (!edit.refusal.empty())
            return edit;
        edit.select = ids;
        std::unordered_set<std::int64_t> groups;
        for (const auto *n : note_edits_detail::pick(of, ids))
            if (n->variation.group)
                groups.insert(n->variation.group);
        const std::unordered_set<std::uint64_t> targets(ids.begin(), ids.end());
        std::map<std::int64_t, int> shared;
        auto entries = Payload::array();
        for (const auto &n : of.notes) {
            const bool targeted = ids.empty() ||
                                  targets.contains(n.id) ||
                                  groups.contains(n.variation.group);
            if (!targeted)
                continue;
            const auto group = n.variation.group;
            if (!group || !shared.contains(group)) {
                const int delta = randomOffset ? randomOffset(chanceAmount)
                                               : std::uniform_int_distribution<int>(-chanceAmount, chanceAmount)(random_);
                shared[group] = n.probability + 100 * delta;
            }
            const int value = std::clamp(shared.at(group), 0, 10000);
            if (value != n.probability)
                entries.push_back({{"note", n.id}, {"prob", value}});
        }
        if (!entries.empty())
            edit.ops.push_back(note_edits_detail::op("note.setVariation",
                                                     {{"clip", of.id}, {"notes", std::move(entries)}},
                                                     "Change Chance"));
        return edit;
    });
}
bool ClipViewPanel::randomize() {
    if (!details_ || !midi() || !finishTool())
        return false;
    const auto offset = [this](int amount) {
        if (randomOffset)
            return randomOffset(amount);
        return std::uniform_int_distribution<int>(-amount, amount)(random_);
    };
    return notes.applyAcross([&](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
        return randomizeVelocities(of, ids, randomAmount, offset);
    });
}
bool ClipViewPanel::ramp() {
    if (!details_ || !midi() || !finishTool())
        return false;
    return notes.applyAcross([this](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
        return rampVelocities(of, ids, rampStart, rampEnd);
    });
}
void ClipViewPanel::numberChanged(Field field, bool typed) {
    if (field == Field::Deviation && details_) {
        if (!finishTool() || !details_) return;
        NoteEditor::VariationValues values;
        for (const auto id : notes.selected()) values.emplace_back(id,deviation);
        notes.applyVariation(values,false);
    } else if (field == Field::ChanceAmount && (typed || !notes.selected().empty()))
        randomizeChance();
    else if (field == Field::RampStart || field == Field::RampEnd)
        ramp();
    else if (field == Field::RandomAmount && typed)
        randomize();
    else if (field == Field::FilterA || field == Field::FilterB || field == Field::FilterC)
        applyFilter();
    else if (field == Field::QuantizeAmount || field == Field::QuantizeSwing)
        keepSettings();
}
void ClipViewPanel::visibilityChanged() {
    if (!isVisible()) {
        finishTool();
        cancelMarkerDrag();
        notes.cancelDrags();
        envelopes.cancelGesture();
        audioEnvelopes.cancelDrag();
        closeEditor();
        cancelFieldDrag();
    }
}
void ClipViewPanel::showEnvelopes(bool show) {
    if ((show && !midi() && !audioLanes()) || envelopesShown_ == show)
        return;
    if (show && (!finishTool() || (!midi() && !audioLanes())))
        return;
    envelopesShown_ = show;
    if (show) {
        cancelMarkerDrag();
        notes.cancelDrags();
    } else
        envelopes.cancelGesture();
    resized();
    repaint();
    if (audio()) {
        if (show) focusIfShowing(audioEnvelopes);
        else focusIfShowing(sample);
    } else if (show)
        focusIfShowing(envelopes);
    else
        focusIfShowing(notes);
}
void ClipViewPanel::resized() {
    // A field open for typing closes when the panels change places under it.
    if (const bool vertical = panelsVertical(); vertical != wasVertical_) {
        wasVertical_ = vertical;
        closeEditor();
    }
    if (editing_ != Field::None) {
        const auto box = fieldBox(editing_);
        if (box.isEmpty())
            closeEditor();
        else
            editor_.setBounds(box);
    }
    if (panelsVertical())
        scroll_ = columnScroll();
    notes.setBounds(editorArea().withTrimmedTop(filterArea().getHeight()).withTrimmedBottom(velocityStripArea().getHeight()));
    sample.setBounds(editorArea());
    const auto header = headerArea();
    const int width = std::clamp(header.getWidth() - 8, 0, 86);
    const int left = audioLanes() ? sampleToolsRight() + 4 : std::max(header.getX() + 4,
        std::min(coloursBox().getRight() + 8, gridBox().getX() - width - 4));
    envelopesTab_.setBounds(left, header.getY() + 1, width, std::max(0, header.getHeight() - 2));
    envelopesTab_.setVisible(midi() || (audioLanes() && left + width + 84 <= header.getRight()));
    envelopesTab_.setToggleState(envelopesShown(), juce::dontSendNotification);
    const int grooveLeft = envelopesTab_.isVisible() ? envelopesTab_.getRight() + 4 : sampleToolsRight() + 4;
    const int room = (midi() ? gridBox().getX() : header.getRight() - 84) - grooveLeft - 4;
    const bool grooveVisible = !grooveIds_.empty() && room >= 60;
    const int grooveTools = room >= 168 ? 104 : 0;
    const int toolHeight = std::max(0,header.getHeight()-2);
    grooveSwap_.setBounds(grooveLeft,header.getY()+1,42,toolHeight);
    grooveCommit_.setBounds(grooveLeft+44,header.getY()+1,58,toolHeight);
    grooveSwap_.setVisible(grooveVisible && grooveTools>0);
    grooveCommit_.setVisible(grooveVisible && grooveTools>0);
    grooveCommit_.setEnabled(grooveChooser_.getSelectedId()>1);
    grooveChooser_.setBounds(grooveLeft+grooveTools,header.getY()+1,std::clamp(room-grooveTools,0,124),toolHeight);
    grooveChooser_.setVisible(grooveVisible);
    notes.setVisible(midi() && !envelopesShown());
    envelopes.setBounds(editorArea());
    envelopes.setVisible(midi() && envelopesShown());
    audioEnvelopes.setBounds(editorArea());
    audioEnvelopes.setVisible(audioLanes() && envelopesShown());
    if (audioEnvelopes.isVisible() && !audioEnvelopes.dragCurrent()) audioEnvelopes.sync();
    sample.setVisible(audio() && !envelopesShown());
    layoutValueFields();
}
void ClipViewPanel::read(const SnapshotReader &reader) {
    grooveIds_.clear();
    if (midiTools_) midiTools_->clearPreview();
    details_.reset();
    node_ = nullptr;
    problem_.clear();
    others_.clear();
    mixed_ = false;
    if (clip_ == 0)
        return;
    auto result = engine::readClipDetails(root.editStore(), clip_);
    if (!result.clip) {
        // The clip is gone (deleted, or undone away): the view shows none.
        clip_ = 0;
        return;
    }
    details_ = std::move(*result.clip);
    if (const auto *track = reader.findTrack(details_->trackId))
        for (const auto &c : track->clips)
            if (c->id == clip_)
                node_ = c.get();
    if (!details_->notesProblem.empty())
        problem_ = "This clip's notes cannot be shown: " + details_->notesProblem;
    else if (!details_->propertiesProblem.empty())
        problem_ = "This clip's properties cannot be shown: " + details_->propertiesProblem;
    // The clip's own signature, else the song's where the clip starts (manual 8.2.4).
    meter_ = textproj::Meter{};
    if (details_->signature.local) {
        meter_.numerator = static_cast<std::uint16_t>(std::clamp<std::int64_t>(details_->signature.numerator, 1, 255));
        meter_.denominator =
            static_cast<std::uint16_t>(std::clamp<std::int64_t>(details_->signature.denominator, 1, 128));
    } else {
        const auto &song = meterAt(details_->posTicks.value_or(0), reader.meters());
        meter_.numerator = song.numerator;
        meter_.denominator = song.denominator;
    }
    clipMeters_.assign(1, meter_);
    // The eight-layer limit belongs to the Note Editor. A mixed selection
    // shows the common properties of every clip, without either editor.
    for (const auto id : shown_) {
        if (id == clip_)
            continue;
        auto other = engine::readClipDetails(root.editStore(), id, midi() && others_.size() + 1 < kMaxClips);
        if (!other.clip || !other.clip->notesProblem.empty())
            continue;
        mixed_ = mixed_ || other.clip->kind != details_->kind;
        ClipLayer layer{std::move(*other.clip), look::trackColour(0)};
        if (layer.details.kind == "audio")
            if (const auto *track = reader.findTrack(layer.details.trackId))
                for (const auto &clip : track->clips)
                    if (clip->id == id && clip->audio) {
                        layer.warped = clip->audio->warpEnabled;
                        layer.warpMode = clip->audio->warpMode;
                        layer.ramMode = clip->audio->ramMode;
                        layer.media = clip->audio->mediaInfo;
                        break;
                    }
        others_.push_back(std::move(layer));
    }
    if (midi() && others_.size() >= kMaxClips)
        others_.erase(others_.begin() + (kMaxClips - 1), others_.end());
    if (audio()) {
        const bool sameGain = std::all_of(others_.begin(), others_.end(), [this](const ClipLayer &layer) {
            return std::abs(layer.details.gainDb - details_->gainDb) < 1e-6;
        });
        gainText_ = sameGain ? clipGainText(details_->gainDb) : juce::String("*");
    }
    refreshGrooveChooser();
}
bool ClipViewPanel::activate(std::int64_t clip) {
    if (!finishTool()) return false;
    if (!midi())
        return false;
    const bool shown = std::any_of(others_.begin(), others_.end(), [clip](const ClipLayer &l) { return l.details.id == clip; });
    if (!shown)
        return false;
    // The view stays where it is; only the clip being edited changes.
    notes.rehome(clip_, clip);
    clip_ = clip;
    wanted_ = clip;
    closeEditor();
    read(root.reader());
    frame(root.reader());
    repaint();
    return true;
}
void ClipViewPanel::setFocus(bool on) {
    focus_ = on;
    repaint();
}
juce::Rectangle<int> ClipViewPanel::scaleFoldSlot() const noexcept {
    const auto trim = trimBox(), focus = focusBox();
    return trim.isEmpty() ? trim : trim.withX((focus.isEmpty() ? trim : focus).getRight() + 4).withWidth(38);
}
juce::Rectangle<int> ClipViewPanel::scaleFoldBox() const noexcept {
    return notes.scaleOn() && !envelopesShown() ? scaleFoldSlot() : juce::Rectangle<int>();
}
int ClipViewPanel::highlightWidth() const noexcept {
    const auto *snapshot = root.reader().get();
    return snapshot && snapshot->scaleMode ? 91 : 54;
}
juce::Rectangle<int> ClipViewPanel::highlightBox() const noexcept {
    const auto fold = scaleFoldBox();
    return fold.isEmpty() ? fold : fold.withX(fold.getRight() + kScaleHeaderGap).withWidth(highlightWidth());
}
juce::Rectangle<int> ClipViewPanel::scaleRow() const noexcept {
    if (panelsFolded_ || !details_)
        return {};
    const auto main = mainArea().reduced(6, 5);
    return main.withY(main.getY() + (audio() && getHeight() < 180 ? 33 : 37)).withHeight(16);
}
juce::Rectangle<int> ClipViewPanel::scaleModeBox() const noexcept {
    return scaleRow().withWidth(kScaleModeWidth);
}
juce::Rectangle<int> ClipViewPanel::scaleRootBox() const noexcept {
    return scaleRow().withTrimmedLeft(kScaleModeWidth + kScaleControlGap).withWidth(kScaleRootWidth);
}
juce::Rectangle<int> ClipViewPanel::scaleNameBox() const noexcept {
    return scaleRow().withTrimmedLeft(kScaleModeWidth + kScaleRootWidth + 2 * kScaleControlGap);
}
bool ClipViewPanel::toggleScaleMode() {
    if (!details_)
        return false;
    // Every shown clip retains its own settings when the mode changes.
    const bool on = !details_->scale.local;
    const bool done = commitForAll([=](const engine::ClipDetails &clip) {
        return setClipScaleMode(clip, on);
    });
    if (midi())
        notes.prune();
    return done;
}
juce::Rectangle<int> ClipViewPanel::focusBox() const noexcept {
    const auto trim = trimBox();
    return trim.isEmpty() || others_.empty() ? juce::Rectangle<int>() : trim.withX(trim.getRight() + 4).withWidth(40);
}
void ClipViewPanel::reread() {
    read(root.reader());
    notes.prune();
    repaint();
}
bool ClipViewPanel::isInterestedInFileDrag(const juce::StringArray &files) {
    return audio() && details_->aliasOf == std::nullopt && files.size() == 1 &&
           libraryFileKind(media::pathFromUtf8(files[0].toStdString())) == LibraryFile::Kind::Audio;
}
void ClipViewPanel::filesDropped(const juce::StringArray &files, int, int) {
    if (!isInterestedInFileDrag(files))
        return;
    if (!root.importAudio) {
        root.say("Replacing a clip's sample needs an open project.");
        return;
    }
    const auto clip = details_->id;
    AudioImport source;
    std::string error;
    if (!root.importAudio(files[0].toStdString(), source, error)) {
        root.say(error.empty() ? "The replacement sample could not be read." : std::move(error));
        return;
    }
    if (root.commitEdit(clip_edit::prepareSetSource(root.editStore(), clip, source.mediaId, source.frames,
                                                    source.sampleRate, std::move(source.media),
                                                    importChoicesFrom(root.commands().settings()).copyIn,
                                                    media::pathFromUtf8(files[0].toStdString()))))
        reread();
}
void ClipViewPanel::refreshGrooveChooser() {
    grooveIds_.clear();
    grooveChooser_.clear(juce::dontSendNotification);
    if (!details_ || mixed_ || details_->aliasOf || !(midi() || (node_ && node_->audio && node_->audio->warpEnabled))) return;
    try {
        const auto pool = groove::read(root.editStore().db());
        if (!pool.available) return;
        grooveIds_.push_back(0);
        grooveChooser_.addItem("None", 1);
        int selection = 1;
        for (const auto& [key, pattern] : pool.patterns) {
            grooveIds_.push_back(key);
            const int item = static_cast<int>(grooveIds_.size());
            grooveChooser_.addItem(juce::String::fromUTF8(pattern.name.c_str()), item);
            if (pool.assignments.contains(clip_) && pool.assignments.at(clip_) == key) selection = item;
        }
        grooveChooser_.setSelectedId(selection, juce::dontSendNotification);
    } catch (const std::exception& ex) { root.say(ex.what()); }
}
bool ClipViewPanel::pickGroove(std::int64_t target, std::int64_t key, const juce::String &file) {
    try {
        const auto pool = groove::read(root.editStore().db());
        if (!pool.available) return false;
        std::vector<OpRequest> edits;
        if (key < 0 || file.isNotEmpty()) {
            // Import and assignment share one edit, including the checks for warped audio.
            std::optional<groove::Pattern> imported;
            if (file.isNotEmpty()) {
                imported = readGrooveFile(media::pathFromUtf8(file.toStdString()));
                groove::validate(*imported);
            }
            const auto& swings = groove::swings();
            if (!imported && !swings.contains(key)) return false;
            const auto& chosen = imported ? *imported : swings.at(key);
            const auto existing = std::ranges::find_if(pool.patterns, [&](const auto& pair) {
                const auto& p = pair.second;
                // A pool edit can keep the name and note positions while changing the groove's feel.
                return p.name == chosen.name && p.length == chosen.length && p.base == chosen.base &&
                       p.quantize == chosen.quantize && p.timing == chosen.timing && p.random == chosen.random &&
                       p.velocity == chosen.velocity &&
                       std::ranges::equal(std::as_bytes(std::span{p.notes}), std::as_bytes(std::span{chosen.notes}));
            });
            if (existing == pool.patterns.end()) {
                key = pool.nextId();
                auto& op = edits.emplace_back();
                op.opType = "groove.set";
                op.label = target ? "Set Clip Groove" : "Add Groove";
                op.payload = groove::edit(key, chosen);
            } else key = existing->first;
        } else if (key && !pool.patterns.contains(key)) return false;
        if (target) {
            if (target == clip_ && !finishTool()) return false;
            const auto source = engine::readClipDetails(root.editStore(), target);
            if (!source.clip || source.clip->aliasOf) return false;
            if (source.clip->kind == "audio") {
                const auto* track = root.reader().findTrack(source.clip->trackId);
                if (!track || !std::ranges::any_of(track->clips, [target](const auto& node) {
                    return node->id == target && node->audio && node->audio->warpEnabled;
                })) {
                    root.say("Turn on Warp to apply a groove to this audio clip.");
                    return false;
                }
            }
            auto& op = edits.emplace_back();
            op.opType = "clip.setGroove";
            op.label = "Set Clip Groove";
            op.payload = {{"id",target},{"groove",key}};
        }
        if (!root.submitEdits(std::move(edits))) return false;
        if (!root.grooves.swapping()) root.browser.refreshGrooves();
        reread();
        resized();
        return true;
    } catch (const std::exception& ex) { root.say(ex.what()); return false; }
}
bool ClipViewPanel::isInterestedInDragSource(const SourceDetails &details) {
    if (BrowserPanel::droppedGroove(details.description) || BrowserPanel::droppedGrooveFile(details.description).isNotEmpty())
        return !grooveIds_.empty();
    return isInterestedInFileDrag(BrowserPanel::droppedFiles(details.description));
}
void ClipViewPanel::itemDropped(const SourceDetails &details) {
    const auto file = BrowserPanel::droppedGrooveFile(details.description);
    if (const auto key = BrowserPanel::droppedGroove(details.description); key || file.isNotEmpty()) {
        if (clip_) pickGroove(clip_, key, file);
        return;
    }
    filesDropped(BrowserPanel::droppedFiles(details.description), details.localPosition.x, details.localPosition.y);
}
void ClipViewPanel::frame(const SnapshotReader &reader) {
    // The selected clips; with none selected, what is already shown stays, as Live's does. The clip
    // being edited stays the same while it is still among them; else it is the one clicked last.
    // Read in place: a steady frame allocates nothing (UI-ARCHITECTURE 8).
    const auto &sel = root.arrangement.geometry.selection;
    const auto selected = sel.clip;
    const bool none = selected == 0 && sel.pickedClips.empty();
    const auto picked = [&](std::int64_t id) {
        return id != 0 && (id == selected || std::find(sel.pickedClips.begin(), sel.pickedClips.end(), id) != sel.pickedClips.end());
    };
    // Whether the selected clips are the ones shown, in the order the arrangement gives them: the
    // clicked clip first, then the others picked.
    const auto sameAsShown = [&] {
        std::size_t at = 0;
        if (selected != 0 && (at >= shown_.size() || shown_[at++] != selected))
            return false;
        for (const auto id : sel.pickedClips)
            if (id != selected && (at >= shown_.size() || shown_[at++] != id))
                return false;
        return at == shown_.size();
    };
    const bool keep = picked(clip_);
    const auto wanted = keep ? clip_ : selected != 0 ? selected : !none ? sel.pickedClips.front() : clip_;
    const auto generation = root.generation();
    // Asked once for each clip and each generation: a selected clip that is gone is not read again
    // until the project moves (an Undo may bring it back).
    const bool other = wanted != wanted_ || !read_ || (!none && !sameAsShown());
    if (other) finishTool();
    const bool refresh = other || generation != generation_;
    if (refresh) {
        wanted_ = wanted;
        clip_ = wanted;
        if (!none) {
            shown_.clear();
            if (selected != 0)
                shown_.push_back(selected);
            for (const auto id : sel.pickedClips)
                if (id != selected)
                    shown_.push_back(id);
        }
        generation_ = generation;
        read_ = true;
        read(reader);
        if (!details_)
            notes.cancelDrags();
        else if (!notes.hasRulerDrag())
            notes.cancelRulerDrag();
        if (!details_ || !sample.hasMarkerDrag())
            sample.cancelMarkerDrag();
        if (audio() && !audioLanes()) envelopesShown_ = false;
        notes.prune();
        resized();
        if (other) {
            closeEditor();
            cancelFieldDrag();
            notes.cancelDrags();
            notes.select({});
            if (midi())
                notes.showClip();
            sample.showClip();
        }
        repaint();
    }
    if (midi())
        notes.frame();
    if (midi() && envelopesShown()) {
        std::shared_ptr<const engine::ClipNode> selectedNode;
        if (details_) {
            if (const auto* track = reader.findTrack(details_->trackId)) {
                const auto find = [this](const auto& clips) {
                    const auto found = std::find_if(clips.begin(), clips.end(),
                                                    [this](const auto& node) { return node && node->id == clip_; });
                    return found == clips.end() ? std::shared_ptr<const engine::ClipNode>{} : *found;
                };
                selectedNode = find(track->clips);
                if (!selectedNode)
                    selectedNode = find(track->takeClips);
            }
        }
        envelopes.setClip(std::move(selectedNode));
    }
    // The Status Bar reads the selected notes: it is drawn again when what it would read changes.
    if (const auto stamp = midi() ? notes.statusStamp() : 0; stamp != statusStamp_) {
        statusStamp_ = stamp;
        root.mark(DirtySet::Status);
    }
    // The frame's own snapshot: the clip's node and its track's colour, and the song's meters for
    // the rulers. They live until the next frame.
    notes.time.meters = &reader.meters();
    sample.time.meters = &clipMeters_;
    node_ = nullptr;
    bool named = false;
    colour_ = look::trackColour(0);
    if (details_) {
        const auto rows = root.arrangement.geometry.rows(reader);
        if (const auto at = rows.find(details_->trackId); at < rows.size()) {
            // The name as the header shows it: a stored "# Audio" shows its number (walk-B B3). It is
            // made again only when the stored name or the number changes: a string made on every frame
            // allocates under MSVC's debug containers, and a frame allocates nothing.
            const auto &stored = rows[at].track->name;
            const auto number = rows[at].number();
            if (!trackNamed_ || trackNumber_ != number || trackStored_ != stored) {
                trackStored_ = stored;
                trackNumber_ = number;
                trackName_ = displayName(stored, number);
                trackNamed_ = true;
            }
            named = true;
            colour_ = details_->color ? look::paletteColour(*details_->color)
                                      : root.arrangement.colourFor(rows[at].position);
            for (const auto &c : rows[at].track->clips)
                if (c->id == clip_)
                    node_ = c.get();
        }
        for (auto &layer : others_)
            if (const auto at = rows.find(layer.details.trackId); at < rows.size())
                layer.colour = layer.details.color ? look::paletteColour(*layer.details.color)
                                                   : root.arrangement.colourFor(rows[at].position);
    }
    if (!named && trackNamed_) { // no clip, or its track is gone: no name, and nothing kept of the last
        trackName_.clear();
        trackStored_.clear();
        trackNamed_ = false;
    }
    if (refresh) {
        if (editing_ != Field::None &&
            (generation != editorGeneration_ || !fieldEnabled(editing_) || fieldBox(editing_).isEmpty()))
            closeEditor();
        sample.updateSource();
        layoutValueFields();
    }
    fitArrangementSelection(reader);
    sample.frame();
}
void ClipViewPanel::fitArrangementSelection(const SnapshotReader &reader) {
    const auto &geometry = root.arrangement.geometry;
    const auto &selection = geometry.selection;
    const int width = audio() ? sample.waveArea().getWidth() : notes.notesArea().getWidth();
    if (!isVisible() || width == 0 || !node_ || !details_ || selection.start == selection.end ||
        !geometry.inSelection(reader, details_->trackId)) {
        fittedRange_.reset();
        return;
    }
    const auto clipEnd = node_->posTicks + node_->lengthTicks;
    const auto from = std::max(node_->posTicks, std::min(selection.start, selection.end));
    const auto to = std::min(clipEnd, std::max(selection.start, selection.end));
    if (from >= to || (geometry.clipSelected(clip_) && from == node_->posTicks && to == clipEnd)) {
        fittedRange_.reset();
        return;
    }
    const auto source = audio() ? sample.sourceRange(from, to) : std::pair{from, to};
    const ArrangementRange range{clip_, from, to, source};
    if (source.first >= source.second || fittedRange_ == range)
        return;
    fittedRange_ = range;
    auto &editor = audio() ? static_cast<juce::Component &>(sample) : static_cast<juce::Component &>(notes);
    auto &time = audio() ? sample.time : notes.time;
    time.fit(source.first, source.second, width, true, 1. / textproj::kPPQ);
    editor.repaint();
}
ClipViewPanel::Readings ClipViewPanel::readings() const {
    Readings out;
    if (!details_)
        return out;
    const auto &d = *details_;
    out.start = unwarpedTimeField(Field::Start) ? sourceClockText(fieldMilliseconds(Field::Start))
                                               : positionText(d.startMarkerTicks, clipMeters_, beatOrigin());
    out.end = unwarpedTimeField(Field::End) ? sourceClockText(fieldMilliseconds(Field::End))
                                           : positionText(endMarkerOf(d), clipMeters_, beatOrigin());
    out.loop = d.loopEnabled;
    const auto &shownScale = clipScaleChoice(d);
    bool sameRoot = true, sameScaleName = true;
    for (const auto &layer : others_) {
        out.loopMixed = out.loopMixed || layer.details.loopEnabled != d.loopEnabled;
        if (node_ && node_->audio) {
            out.warpMixed = out.warpMixed || layer.warped != node_->audio->warpEnabled;
            if (layer.ramMode != node_->audio->ramMode)
                out.ramMixed = true;
        }
        out.activatorMixed = out.activatorMixed || layer.details.muted != d.muted;
        const auto &other = clipScaleChoice(layer.details);
        sameRoot = sameRoot && other.root == shownScale.root;
        sameScaleName = sameScaleName && other.id == shownScale.id;
        out.scaleModeMixed = out.scaleModeMixed || layer.details.scale.local != d.scale.local;
    }
    const auto count = juce::String(static_cast<juce::int64>(others_.size() + 1));
    // The title gives the number of clips in a group (manual 8.1.1.2).
    out.title = !others_.empty() ? count + (mixed_ ? " Clips" : audio() ? " Audio Clips" : " MIDI Clips")
                : !d.name.empty() ? juce::String(d.name)
                                  : juce::String(juce::CharPointer_UTF8(trackName_.data()), juce::CharPointer_UTF8(trackName_.data() + trackName_.size()));
    if (audio()) {
        const auto *media = node_ && node_->audio && node_->audio->mediaInfo ? &*node_->audio->mediaInfo : nullptr;
        if (!others_.empty())
            out.sampleName = count + " Samples";
        else if (media)
            out.sampleName = juce::String(media->originalName);
        if (media || !others_.empty()) {
            const auto measure = [&](std::optional<std::int64_t> engine::AudioMediaIdentity::*member, const char *unit) {
                const auto value = media ? media->*member : std::nullopt;
                for (const auto &layer : others_)
                    if ((layer.media ? (*layer.media).*member : std::nullopt) != value)
                        return juce::String("*");
                return (value ? juce::String(static_cast<juce::int64>(*value)) : juce::String::fromUTF8("—")) + unit;
            };
            out.sampleProperties = measure(&engine::AudioMediaIdentity::sampleRate, " Hz") + "   " +
                                   measure(&engine::AudioMediaIdentity::bitDepth, " bit") + "   " +
                                   measure(&engine::AudioMediaIdentity::channels, " ch");
        }
    }
    out.position = positionText(d.loopStartTicks, clipMeters_, beatOrigin());
    out.length = lengthText(loopLengthOf(d), meter_);
    const bool sameSignature = std::all_of(others_.begin(), others_.end(), [this](const ClipLayer &layer) {
        if (layer.details.signature.local)
            return layer.details.signature.numerator == static_cast<std::int64_t>(meter_.numerator) &&
                   layer.details.signature.denominator == static_cast<std::int64_t>(meter_.denominator);
        const auto &song = meterAt(layer.details.posTicks.value_or(0), root.reader().meters());
        return song.numerator == meter_.numerator && song.denominator == meter_.denominator;
    });
    out.signature = sameSignature ? juce::String(meter_.numerator) + " / " + juce::String(meter_.denominator) : juce::String("*");
    out.scaleRoot = sameRoot ? juce::String(scaleRootName(static_cast<int>(shownScale.root))) : juce::String("*");
    const auto *known = findScale(shownScale.id);
    const auto scaleName = juce::String(shownScale.id);
    out.scaleName = !sameScaleName ? "*" : known ? juce::String(known->name)
                                               : scaleName.substring(0, 1).toUpperCase() + scaleName.substring(1);
    // The Pitch and Time panel: the lowest and highest key of the notes it would act on, and the
    // transposition, which is nothing until its field is dragged or typed into.
    out.transpose = "0 st";
    {
        std::vector<engine::ClipNote> acted;
        for (const auto &n : d.notes)
            if (notes.selected().empty() || notes.isSelected(n.id))
                acted.push_back(n);
        if (const auto keys = keyRange(acted))
            out.range = juce::String(notes.named(keys->low)) + " - " + juce::String(notes.named(keys->high));
    }
    // While a field is dragged it reads where the drag would put it.
    if (dragged_ && pressed_ != Field::None) {
        if (pressed_ == Field::Transpose) {
            out.transpose = (dragSteps_ > 0 ? juce::String("+") : juce::String()) + juce::String(dragSteps_) + " st";
        } else if (pressed_ == Field::Signature) {
            const auto s = adjustedSignature(pressPart_, dragSteps_);
            out.signature = juce::String(s.first) + " / " + juce::String(s.second);
        } else if (pressed_ == Field::Length) {
            out.length = lengthText(adjustedTicks(pressed_, pressPart_, dragSteps_), meter_);
        } else if (pressed_ == Field::Start || pressed_ == Field::End || pressed_ == Field::Position) {
            auto &shown = pressed_ == Field::Start ? out.start : pressed_ == Field::End ? out.end : out.position;
            shown = unwarpedTimeField(pressed_)
                ? sourceClockText(adjustedMilliseconds(pressed_, pressPart_, dragSteps_))
                : positionText(adjustedTicks(pressed_, pressPart_, dragSteps_), clipMeters_, beatOrigin());
        }
    }
    const auto &time = midi() ? notes.time : sample.time;
    out.grid = juce::String(gridLabel(time.gridQuarters(), time.grid.triplet));
    return out;
}
// ---- The Main panel's fields (manual 8.2; worklist G2) ----------------------------------------
namespace {
constexpr int kFieldLabel = 15, kFieldBox = 16;
constexpr int kDenominators[] = {1, 2, 4, 8, 16};
}
juce::Rectangle<int> ClipViewPanel::fieldBox(Field field) const noexcept {
    if (field == Field::WarpValue || field == Field::WarpFlux) {
        const auto mode = warpModeBox();
        if (mode.isEmpty() || !warpControl(field))
            return {};
        const auto left = std::max({mode.getRight(), ramBox().getRight(), beatsBox(false).getRight(),
                                    beatsBox(true).getRight()}) + 4 + (field == Field::WarpFlux ? 110 : 0);
        const int width = field == Field::WarpFlux ? 78 : 106;
        if (left + width + 84 > headerArea().getRight())
            return {};
        return {left, mode.getY(), width, mode.getHeight()};
    }
    if (field == Field::SourceTempo) {
        const auto header = headerArea();
        const auto warp = warpBox();
        if (!others_.empty() || warp.isEmpty() || header.getWidth() < 285)
            return {};
        return {warp.getRight() + 4, warp.getY(), 75, warp.getHeight()};
    }
    const auto main = mainArea().reduced(6, 5);
    const int half = (main.getWidth() - 6) / 2;
    if (field == Field::Pitch || field == Field::Detune) {
        if (panelsFolded_ || !audio())
            return {};
        return {main.getX() + (field == Field::Detune ? half + 6 : 0),
                main.getY() + (getHeight() < 180 ? 112 : 142), half, kFieldBox};
    }
    const bool compactAudio = audio() && getHeight() < 180;
    const int row = field == Field::Start || field == Field::End          ? 0
                    : field == Field::Position || field == Field::Length ? (compactAudio ? 49 : 58)
                                                                         : (compactAudio ? 81 : 95);
    const int column = field == Field::End || field == Field::Length || field == Field::Gain ? 1 : 0;
    if (field == Field::None)
        return {};
    if (field == Field::Gain && (!audio() || panelsFolded_))
        return {};
    if (panelsFolded_ && (field == Field::Start || field == Field::End || field == Field::Position || field == Field::Length ||
                          field == Field::Signature))
        return {};
    if (field == Field::Transpose) {
        const auto fit = toolBox(Tool::FitToScale);
        return fit.isEmpty() ? fit : fit.withX(toolsArea().getX() + 6);
    }
    if (field == Field::Interval) {
        const auto add = toolBox(Tool::AddInterval);
        return add.isEmpty() ? add : add.withX(toolsArea().getX() + 6);
    }
    if (field == Field::Stretch) {
        // In the first column, beside x2 and /2.
        const auto fit = toolBox(Tool::FitToScale), twice = toolBox(Tool::Double);
        return fit.isEmpty() || twice.isEmpty() ? juce::Rectangle<int>() : fit.withX(toolsArea().getX() + 6).withY(twice.getY());
    }
    if (field == Field::FilterA || field == Field::FilterB || field == Field::FilterC) {
        // In the filter bar: each after its name, beside the chooser.
        const int slot = field == Field::FilterA ? 0 : field == Field::FilterB ? 1 : 2;
        const auto chooser = filterChooserBox();
        if (chooser.isEmpty() || slot >= filterFieldCount())
            return {};
        return {chooser.getRight() + 8 + slot * 92 + 46, chooser.getY(), 40, chooser.getHeight()};
    }
    if (field == Field::Name)
        return panelsFolded_ ? juce::Rectangle<int>() : titleArea().withTrimmedLeft(20).reduced(0, 1);
    if (field == Field::QuantizeAmount || field == Field::QuantizeSwing) {
        // Under Start and End, at the foot of the Functions tab.
        const auto above = field == Field::QuantizeAmount ? quantizeStartBox() : quantizeEndBox();
        return above.isEmpty() ? above : above.withY(above.getY() + kToolRow);
    }
    if (field == Field::ChanceAmount || field == Field::Deviation) {
        if (field == Field::ChanceAmount) {
            const auto button = chanceControl(0);
            return button.isEmpty() ? button : juce::Rectangle<int>(button.getRight()+4,button.getY(),40,button.getHeight());
        }
        if (!details_ || !details_->variationsAvailable) return {};
        const auto end = fieldBox(Field::RampEnd);
        const juce::Rectangle<int> box(end.getRight()+64,end.getY(),56,end.getHeight());
        return velocityStripArea().contains(box) ? box : juce::Rectangle<int>();
    }
    if (field == Field::RandomAmount || field == Field::RampStart || field == Field::RampEnd) {
        // In the strip under the lanes: the amount beside Randomize, then the Ramp's two values.
        const auto button = randomizeBox();
        if (button.isEmpty())
            return {};
        const int x = field == Field::RandomAmount ? button.getRight() + 4 : field == Field::RampStart ? button.getRight() + 96 : button.getRight() + 136;
        return {x, button.getY(), 36, button.getHeight()};
    }
    if (field == Field::VelocityAmount || field == Field::VelocityPercent || field == Field::VelocityLow ||
        field == Field::VelocityHigh || field == Field::Voices) {
        // Each sits in the first column beside its button; Limit's two share a row above it.
        const auto add = toolBox(Tool::VelocityAdd);
        if (add.isEmpty())
            return {};
        const int left = toolsArea().getX() + 6;
        const int below = field == Field::VelocityAmount ? 0 : field == Field::VelocityPercent ? 1 : field == Field::Voices ? 6 : 2;
        const auto box = add.withY(add.getY() + below * kToolRow);
        return field == Field::VelocityHigh ? box : box.withX(left);
    }
    return {main.getX() + column * (half + 6), main.getY() + row + kFieldLabel, half, kFieldBox};
}
// ---- The Pitch and Time panel (manual 8.5; STEP-7-PLAN 7.7 step 4) -----------------------------
juce::Rectangle<int> ClipViewPanel::toolsArea() const noexcept {
    if (!midi() || panelsFolded_)
        return {};
    // Stacked, under the Main panel and a line; side by side, beside it.
    if (panelsVertical()) {
        // As high as its tab, or to the view's foot; moved with the column.
        const int scrolled = columnScroll(), top = kTitleHeight + kMainHeight + programHeight() + 1 - scrolled;
        return {0, top, kToolsWidth, std::max(0, std::max(getHeight(), columnHeight() - scrolled) - top)};
    }
    return {kPanelWidth + 1, 0, kToolsWidth - 1, getHeight()};
}
// ---- The stacked column's scrolling ------------------------------------------------------------
juce::Rectangle<int> ClipViewPanel::columnArea() const noexcept {
    return panelsVertical() ? juce::Rectangle<int>(0, kTitleHeight, kToolsWidth, std::max(0, getHeight() - kTitleHeight)) : juce::Rectangle<int>();
}
int ClipViewPanel::columnHeight() const noexcept {
    // The rows under each tab's title, by the lowest thing on it: Legato, the Quantize amounts, the overlaps.
    static constexpr int kRows[kToolTabs] = {6, 10, 5, 9, 9};
    return kTitleHeight + kMainHeight + programHeight() + 1 + 2 * kTitleHeight + 5 + kRows[toolsTab_] * kToolRow + kFieldBox + 5;
}
int ClipViewPanel::columnScrollLimit() const noexcept { return panelsVertical() ? std::max(0, columnHeight() - getHeight()) : 0; }
bool ClipViewPanel::scrollColumn(int to) {
    const int from = columnScroll();
    scroll_ = std::clamp(to, 0, columnScrollLimit());
    if (scroll_ == from)
        return false;
    // A field open for typing closes when the column moves under it.
    closeEditor();
    cancelFieldDrag();
    layoutValueFields();
    repaint();
    return true;
}
juce::Rectangle<int> ClipViewPanel::scrollThumb() const noexcept {
    const int limit = columnScrollLimit();
    const auto view = columnArea();
    if (limit <= 0 || view.getHeight() < 24)
        return {};
    // In the margin between the fields and the panels' edge; as long as the part of the column in view.
    const int height = std::max(12, view.getHeight() * view.getHeight() / (view.getHeight() + limit));
    return {view.getRight() - 6, view.getY() + (view.getHeight() - height) * columnScroll() / limit, 3, height};
}
void ClipViewPanel::mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &w) {
    if (columnScrollLimit() > 0 && e.x < panelWidth())
        scrollColumn(columnScroll() - static_cast<int>(std::lround(w.deltaY * 180.f)));
    else
        juce::Component::mouseWheelMove(e, w);
}
juce::Rectangle<int> ClipViewPanel::rangeBox() const noexcept {
    const auto inner = toolsArea().withTrimmedTop(2 * kTitleHeight).reduced(6, 5);
    return inner.isEmpty() || toolsTab_ != 0 ? juce::Rectangle<int>() : inner.withHeight(kFieldBox);
}
juce::Rectangle<int> ClipViewPanel::toolBox(Tool tool) const noexcept {
    const auto inner = toolsArea().withTrimmedTop(2 * kTitleHeight).reduced(6, 5);
    if (inner.isEmpty())
        return {};
    if (tabOf(tool) != toolsTab_)
        return {};
    const int half = (inner.getWidth() - 6) / 2;
    // Two columns of rows; on Pitch and Time the range has the first row, and a field often the first column.
    int row = 1, column = 1;
    switch (tool) {
    // Functions.
    case Tool::VelocityAdd:
        break;
    case Tool::VelocityScale:
        row = 2;
        break;
    case Tool::VelocityLimit:
        row = 4, column = 0;
        break;
    case Tool::DeleteDoubles:
        row = 6, column = 0;
        break;
    case Tool::RestrictPolyphony:
        row = 7;
        break;
    case Tool::Quantize:
        row = 8, column = 0;
        break;
    // Pitch and Time, as Live's.
    case Tool::FitToScale:
        break;
    case Tool::Invert:
        row = 2, column = 0;
        break;
    case Tool::Reverse:
        row = 2;
        break;
    case Tool::AddInterval:
        row = 3;
        break;
    case Tool::Double:
    case Tool::Halve: {
        // x2 and /2 share the place beside the Stretch control.
        const int each = (half - 4) / 2;
        return {inner.getX() + half + 6 + (tool == Tool::Halve ? each + 4 : 0), inner.getY() + 4 * kToolRow, each, kFieldBox};
    }
    case Tool::FixedLength:
        row = 5;
        break;
    case Tool::Legato:
        row = 6, column = 0;
        break;
    // Chords.
    case Tool::Chord:
        row = 1;
        break;
    case Tool::InvertUp:
        row = 2, column = 0;
        break;
    case Tool::InvertDown:
        row = 2;
        break;
    case Tool::Drop2:
        row = 3, column = 0;
        break;
    case Tool::Drop3:
        row = 3;
        break;
    case Tool::OverlapsMono:
        row = 5, column = 0;
        break;
    case Tool::OverlapsPoly:
        row = 5;
        break;
    }
    return {inner.getX() + column * (half + 6), inner.getY() + row * kToolRow, half, kFieldBox};
}
int ClipViewPanel::tabOf(Tool tool) noexcept {
    switch (tool) {
    case Tool::VelocityAdd:
    case Tool::VelocityScale:
    case Tool::VelocityLimit:
    case Tool::DeleteDoubles:
    case Tool::RestrictPolyphony:
    case Tool::Quantize:
        return 1;
    case Tool::Chord:
    case Tool::InvertUp:
    case Tool::InvertDown:
    case Tool::Drop2:
    case Tool::Drop3:
    case Tool::OverlapsMono:
    case Tool::OverlapsPoly:
        return 2;
    default:
        return 0;
    }
}
void ClipViewPanel::setToolsTab(int tab) {
    if (tab != toolsTab_ && !finishTool()) return;
    toolsTab_ = std::clamp(tab, 0, kToolTabs - 1);
    if (toolsTab_ >= 3) {
        if (!midiTools_) {
            midiTools_ = std::make_unique<MidiToolPanel>(*this);
            toolViewport_ = std::make_unique<juce::Viewport>();
            toolViewport_->setScrollBarThickness(8);
            toolViewport_->setScrollBarsShown(true, false);
            toolViewport_->setViewedComponent(midiTools_.get(), false);
            addChildComponent(*toolViewport_);
        }
        midiTools_->showTool(toolsTab_ == 4);
    }
    scroll_ = columnScroll();
    closeEditor();
    layoutValueFields();
    repaint();
}
juce::Rectangle<int> ClipViewPanel::tabBox(int tab) const noexcept {
    const auto title = toolsArea().withHeight(kTitleHeight);
    if (title.isEmpty() || tab < 0 || tab >= kToolTabs)
        return {};
    if (tab >= 3) {
        const auto row = title.translated(0, kTitleHeight);
        const int half = row.getWidth() / 2;
        return tab == 3 ? row.withWidth(half) : row.withTrimmedLeft(half);
    }
    return tab == 0 ? title.withWidth(88) : tab == 1 ? title.withTrimmedLeft(88).withWidth(62) : title.withTrimmedLeft(150);
}
juce::Rectangle<int> ClipViewPanel::durationBox() const noexcept {
    const auto set = toolBox(Tool::FixedLength);
    return set.isEmpty() ? set : set.withX(toolsArea().getX() + 6);
}
juce::PopupMenu ClipViewPanel::durationMenu() const {
    juce::PopupMenu menu;
    for (std::size_t i = 0; i < kDurations.size(); ++i)
        menu.addItem(static_cast<int>(i) + 1, kDurations[i].name, true, i == duration_);
    return menu;
}
bool ClipViewPanel::chooseDuration(int item) {
    if (item < 1 || item > static_cast<int>(kDurations.size()))
        return false;
    duration_ = static_cast<std::size_t>(item - 1);
    repaint();
    return true;
}
std::int64_t ClipViewPanel::durationTicks() const noexcept {
    const auto fixed = kDurations[duration_].ticks;
    return fixed > 0 ? fixed : notes.gridTicks();
}
bool ClipViewPanel::stretch(int percent) {
    if (!details_ || !midi())
        return false;
    if (percent < 10 || percent > 1000) {
        root.say("A stretch is 10 to 1000 per cent.");
        return false;
    }
    if (percent == 100)
        return true;
    if (!finishTool())
        return false;
    return notes.applyAcross([percent](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
        return stretchNotes(of, ids, percent, 100);
    });
}
int *ClipViewPanel::plainField(Field field, int *low, int *high) noexcept {
    const auto range = [&](int a, int b) {
        if (low != nullptr)
            *low = a;
        if (high != nullptr)
            *high = b;
    };
    if (field == Field::FilterA || field == Field::FilterB || field == Field::FilterC) {
        const int slot = field == Field::FilterA ? 0 : field == Field::FilterB ? 1 : 2;
        if (!filtersShown_ || slot >= filterFieldCount())
            return nullptr;
        switch (filter_) {
        case NoteFilter::Time:
            range(slot == 1 ? 1 : 0, 9999);
            return slot == 0 ? &filterTimeStart : slot == 1 ? &filterTimeLength : &filterTimeRepeat;
        case NoteFilter::Chance:
            range(0, 100);
            return slot == 0 ? &filters.chanceMin : &filters.chanceMax;
        case NoteFilter::Count:
            range(slot == 0 ? 1 : 0, 64);
            return slot == 0 ? &filters.every : &filters.offset;
        case NoteFilter::Duration:
            range(1, 512);
            return slot == 0 ? &filterDurationMin : &filterDurationMax;
        case NoteFilter::Velocity:
            range(1, 127);
            return slot == 0 ? &filters.velocityMin : &filters.velocityMax;
        default:
            return nullptr;
        }
    }
    switch (field) {
    case Field::VelocityAmount:
        range(-127, 127);
        return &velocityAmount;
    case Field::VelocityPercent:
        range(0, 300);
        return &velocityPercent;
    case Field::VelocityLow:
        range(1, 127);
        return &velocityLow;
    case Field::VelocityHigh:
        range(1, 127);
        return &velocityHigh;
    case Field::Voices:
        range(1, 16);
        return &voices;
    case Field::Interval:
        range(-48, 48);
        return &intervalSize;
    case Field::QuantizeAmount:
        range(0, 100);
        return &quantizeAmount;
    case Field::QuantizeSwing:
        range(0, 100);
        return &quantizeSwing;
    case Field::ChanceAmount:
        range(0,100);
        return &chanceAmount;
    case Field::Deviation:
        range(-126,126);
        return &deviation;
    case Field::RandomAmount:
        range(0, 127);
        return &randomAmount;
    case Field::RampStart:
        range(1, 127);
        return &rampStart;
    case Field::RampEnd:
        range(1, 127);
        return &rampEnd;
    default:
        return nullptr;
    }
}
const char *ClipViewPanel::toolName(Tool tool) noexcept {
    switch (tool) {
    case Tool::VelocityAdd:
        return "Add";
    case Tool::VelocityScale:
        return "Scale";
    case Tool::VelocityLimit:
        return "Limit";
    case Tool::DeleteDoubles:
        return "Del. Doubles";
    case Tool::RestrictPolyphony:
        return "Restrict Poly";
    case Tool::Quantize:
        return "Quantize";
    case Tool::FitToScale:
        return "Fit to Scale";
    case Tool::Invert:
        return "Invert";
    case Tool::Reverse:
        return "Reverse";
    case Tool::Double:
        return "x2";
    case Tool::Halve:
        return "/2";
    case Tool::Legato:
        return "Legato";
    case Tool::FixedLength:
        return "Set Length";
    case Tool::AddInterval:
        return "Add Interval";
    case Tool::OverlapsMono:
        return "Overlap Mono";
    case Tool::OverlapsPoly:
        return "Overlap Poly";
    case Tool::Chord:
        return "Add Chord";
    case Tool::InvertUp:
        return "Inversion Up";
    case Tool::InvertDown:
        return "Inversion Dn";
    case Tool::Drop2:
        return "Drop 2";
    case Tool::Drop3:
        return "Drop 3";
    }
    return "";
}
juce::Rectangle<int> ClipViewPanel::chordBox() const noexcept {
    const auto add = toolBox(Tool::Chord);
    return add.isEmpty() ? add : add.withX(toolsArea().getX() + 6);
}
juce::PopupMenu ClipViewPanel::chordMenu() const {
    juce::PopupMenu menu;
    int id = 1;
    for (const auto &type : kChordTypes) {
        menu.addItem(id, type.name, true, static_cast<std::size_t>(id - 1) == chord_);
        ++id;
    }
    return menu;
}
bool ClipViewPanel::chooseChord(int item) {
    if (item < 1 || item > static_cast<int>(kChordTypes.size()))
        return false;
    chord_ = static_cast<std::size_t>(item - 1);
    repaint();
    return true;
}
bool ClipViewPanel::runTool(Tool tool) {
    if (!details_ || !midi() || !finishTool())
        return false;
    switch (tool) {
    case Tool::FitToScale:
        return notes.applyAcross([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return fitNotesToScale(of, ids, static_cast<int>(of.scale.root), of.scale.mask);
        });
    case Tool::Invert:
        return notes.applyAcross([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return invertNotes(of, ids);
        });
    case Tool::Reverse:
        return notes.applyAcross([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return reverseNotes(of, ids);
        });
    case Tool::Double:
        return notes.applyAcross([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return stretchNotes(of, ids, 2, 1);
        });
    case Tool::Halve:
        return notes.applyAcross([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return stretchNotes(of, ids, 1, 2);
        });
    case Tool::Legato: {
        // The last notes reach the end of the time selection, else the loop end (SC-236).
        const auto range = notes.timeSelection();
        return notes.applyAcross([range](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            std::optional<std::int64_t> end;
            if (range)
                end = ClipWindow::of(of).toSource(range->second);
            return legatoNotes(of, ids, end);
        });
    }
    case Tool::FixedLength: {
        // Set Length (manual 10.5.9.6): the Duration chooser's length for the selected notes, or all;
        // with Time Range chosen, Fit to Time Range (10.5.5).
        if (kDurations[duration_].ticks < 0)
            return notes.fitToRange();
        const auto length = durationTicks();
        return notes.applyAcross([length](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            auto set = fixedLengths(of, ids, length);
            for (auto &o : set.ops)
                o.label = "Set Length";
            return set;
        });
    }
    case Tool::AddInterval:
        return notes.applyAcross([this](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return addInterval(of, ids, intervalSize, of.scale.local ? of.scale.mask : 0, static_cast<int>(of.scale.root));
        });
    case Tool::OverlapsMono:
        return notes.applyAcross([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return deleteOverlaps(of, ids, false);
        });
    case Tool::OverlapsPoly:
        return notes.applyAcross([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return deleteOverlaps(of, ids, true);
        });
    case Tool::Chord: {
        const auto &type = chordType();
        return notes.applyAcross([&type](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return makeChords(of, ids, type);
        });
    }
    case Tool::InvertUp:
        return notes.applyAcross([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return invertChords(of, ids, true);
        });
    case Tool::InvertDown:
        return notes.applyAcross([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return invertChords(of, ids, false);
        });
    case Tool::Drop2:
        return notes.applyAcross([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return dropVoicing(of, ids, {2}, "Drop 2");
        });
    case Tool::Drop3:
        return notes.applyAcross([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return dropVoicing(of, ids, {3}, "Drop 3");
        });
    case Tool::VelocityAdd:
        return notes.applyAcross([this](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return addToVelocities(of, ids, velocityAmount);
        });
    case Tool::VelocityScale:
        return notes.applyAcross([this](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return scaleVelocities(of, ids, velocityPercent);
        });
    case Tool::VelocityLimit:
        return notes.applyAcross([this](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return limitVelocities(of, ids, velocityLow, velocityHigh);
        });
    case Tool::DeleteDoubles:
        return notes.applyAcross([](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return deleteDoubles(of, ids);
        });
    case Tool::RestrictPolyphony:
        return notes.applyAcross([this](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
            return restrictPolyphony(of, ids, voices);
        });
    case Tool::Quantize:
        return notes.quantize();
    }
    return false;
}
bool ClipViewPanel::transpose(int semitones) {
    return details_ && midi() && finishTool() && notes.applyAcross([semitones](const engine::ClipDetails &of, const std::vector<std::uint64_t> &ids) {
        return transposeNotes(of, ids, semitones);
    });
}
juce::Rectangle<int> ClipViewPanel::programBox(int index) const noexcept {
    if (panelsFolded_ || !programHeight() || index < 0 || index >= 3)
        return {};
    const auto area = mainArea().reduced(6, 0);
    const int width = (area.getWidth() - 6) / 3;
    return {area.getX() + index * (width + 3), area.getY() + kMainHeight + kFieldLabel, width, kFieldBox};
}
int ClipViewPanel::programValue(int index) const noexcept {
    if (!programHeight() || index < 0 || index >= 3)
        return -1;
    const auto member = kProgramFields[static_cast<std::size_t>(index)];
    const int selected = (*details_->midiProgram).*member;
    const bool same = std::ranges::all_of(others_, [=](const ClipLayer &layer) {
        return layer.details.midiProgram && (*layer.details.midiProgram).*member == selected;
    });
    return same ? selected : -1;
}
bool ClipViewPanel::chooseProgram(int index, int value) {
    if (!programHeight() || index < 0 || index >= 3 || value < 0 || value > 128)
        return false;
    return commitForAll([=](const engine::ClipDetails &clip) {
        TrackEdit edit;
        if (!clip.midiProgram)
            return edit;
        auto next = *clip.midiProgram;
        next.*kProgramFields[static_cast<std::size_t>(index)] = value;
        if (next != *clip.midiProgram) {
            Payload fields{{"id", clip.id}};
            if (next.bank) fields["bank"] = next.bank;
            if (next.subBank) fields["subBank"] = next.subBank;
            if (next.program) fields["program"] = next.program;
            edit.ops.push_back(track_edits_detail::op("clip.setProgram", std::move(fields), "Change Clip Program"));
        }
        return edit;
    });
}
juce::PopupMenu ClipViewPanel::scaleMenu(bool roots) const {
    // Live's two choosers (manual 8.2.5): the root note, and the scale's name. Item ids are from 1.
    juce::PopupMenu menu;
    if (!details_)
        return menu;
    const auto &choice = clipScaleChoice(*details_);
    const bool same = std::ranges::all_of(others_, [&](const ClipLayer &layer) {
        const auto &other = clipScaleChoice(layer.details);
        return roots ? other.root == choice.root : other.id == choice.id;
    });
    if (roots) {
        for (int note = 0; note < 12; ++note)
            menu.addItem(note + 1, scaleRootName(note), true, same && choice.root == note);
    } else {
        int id = 1;
        for (const auto &scale : kScales)
            menu.addItem(id++, scale.name, true, same && choice.id == scale.id);
    }
    return menu;
}
bool ClipViewPanel::chooseScale(bool roots, int item) {
    if (!details_ || item < 1)
        return false;
    // Only the selected property changes across the group (manual 10.8).
    if (roots) {
        if (item > 12)
            return false;
        const auto tonic = static_cast<std::int64_t>(item - 1);
        return commitForAll([tonic](const engine::ClipDetails &clip) {
            const auto &choice = clipScaleChoice(clip);
            return setClipScale(clip, tonic, choice.id, choice.mask);
        });
    }
    if (item > static_cast<int>(kScales.size()))
        return false;
    const auto &scale = kScales[static_cast<std::size_t>(item - 1)];
    const std::string id = scale.id;
    const auto mask = scale.mask;
    return commitForAll([&](const engine::ClipDetails &clip) {
        return setClipScale(clip, clipScaleChoice(clip).root, id, mask);
    });
}
void ClipViewPanel::showScaleMenu(bool roots) {
    auto menu = scaleMenu(roots);
    if (onScaleMenu) {
        onScaleMenu(roots, menu);
        return;
    }
    juce::Component::SafePointer<ClipViewPanel> safe(this);
    menu.showMenuAsync(
        juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(roots ? scaleRootBox() : scaleNameBox())),
        [safe, roots, clip = clip_](int item) {
            if (safe != nullptr && item > 0 && safe->clip() == clip)
                safe->chooseScale(roots, item);
        });
}
juce::Rectangle<int> ClipViewPanel::setBox(Field field) const noexcept {
    if (field != Field::Start && field != Field::End && field != Field::Position && field != Field::Length)
        return {};
    const auto box = fieldBox(field);
    if (box.isEmpty())
        return {};
    return {box.getRight() - 24, box.getY() - kFieldLabel + 2, 24, 11};
}
juce::Rectangle<int> ClipViewPanel::loopBox() const noexcept {
    const auto signature = fieldBox(Field::Signature);
    if (signature.isEmpty())
        return {};
    const auto right = mainArea().getRight() - 6;
    return {right - kLoopWidth, signature.getY() - kFieldLabel + 1, kLoopWidth, kFieldLabel - 2};
}
juce::Rectangle<int> ClipViewPanel::warpBox() const noexcept {
    const auto header = headerArea();
    if (!audio() || !node_ || !node_->audio || header.getWidth() < 198)
        return {};
    return {header.getX() + 72, header.getY() + 2, 52, 13};
}
juce::Rectangle<int> ClipViewPanel::ramBox() const noexcept {
    const auto mode = warpModeBox();
    if (mode.isEmpty() || !node_->audio->ramMode.has_value() ||
        std::any_of(others_.begin(), others_.end(), [](const ClipLayer &layer) { return !layer.ramMode.has_value(); }))
        return {};
    const auto left = mode.getRight() + 4;
    if (headerArea().getRight() - left < 36 + 84)
        return {};
    return {left, mode.getY(), 36, mode.getHeight()};
}
namespace {
constexpr int preserveValues[] = {0, 1, 2, 4, 8, 16, 32};
constexpr const char *preserveNames[] = {"Transients", "1 Bar", "1/2", "1/4", "1/8", "1/16", "1/32"};
constexpr const char *loopNames[] = {"Off", "Forward", "Back-and-Forth"};
}
std::optional<ClipViewPanel::WarpControl> ClipViewPanel::warpControl(Field field) const noexcept {
    if (!details_ || !details_->warpSettings || !others_.empty() || !node_ || !node_->audio ||
        !node_->audio->warpEnabled)
        return {};
    const auto mode = audio::parseWarpMode(node_->audio->warpMode);
    const auto &s = *details_->warpSettings;
    if (field == Field::WarpFlux && mode == audio::WarpMode::Texture)
        return WarpControl{"fluctuation", "Flux", s.fluctuation, 0., 100., 25.};
    if (field != Field::WarpValue)
        return {};
    if (mode == audio::WarpMode::Beats)
        return WarpControl{"transient_envelope", "Envelope", static_cast<double>(s.transientEnvelope), 0., 100., 100., true};
    if (mode == audio::WarpMode::Tones)
        return WarpControl{"tones_grain", "Grain Size", s.tonesGrain, 1., 1000., 30.};
    if (mode == audio::WarpMode::Texture)
        return WarpControl{"texture_grain", "Grain Size", s.textureGrain, 1., 1000., 65.};
    if (mode == audio::WarpMode::ComplexPro)
        return WarpControl{"formants", "Formants", s.formants, 0., 100., 100.};
    return {};
}
bool ClipViewPanel::commitWarpValue(const char *key, double value) {
    if (!root.submitEdit("audioClip.setWarpSettings", {{"id", clip_}, {"settings", {{key, value}}}}, "Change Warp Settings"))
        return false;
    reread();
    return true;
}
juce::Rectangle<int> ClipViewPanel::beatsBox(bool loop) const noexcept {
    const auto mode = warpModeBox();
    if (mode.isEmpty() || !details_ || !details_->warpSettings || !others_.empty() ||
        audio::parseWarpMode(node_->audio->warpMode) != audio::WarpMode::Beats)
        return {};
    const auto left = std::max(mode.getRight(), ramBox().getRight()) + 4 + (loop ? 94 : 0);
    const int width = loop ? 108 : 90;
    if (left + width + 84 > headerArea().getRight())
        return {};
    return {left, mode.getY(), width, mode.getHeight()};
}
juce::PopupMenu ClipViewPanel::beatsMenu(bool loop) const {
    juce::PopupMenu menu;
    if (beatsBox(loop).isEmpty())
        return menu;
    const auto &s = *details_->warpSettings;
    for (int i = 0; i < (loop ? 3 : 7); ++i)
        menu.addItem(i + 1, loop ? loopNames[i] : preserveNames[i], true,
                     loop ? i == s.loopMode : preserveValues[i] == s.preserve);
    return menu;
}
bool ClipViewPanel::chooseBeats(bool loop, int item) {
    if (beatsBox(loop).isEmpty() || item < 1 || item > (loop ? 3 : 7))
        return false;
    return commitWarpValue(loop ? "loop_mode" : "preserve", loop ? item - 1 : preserveValues[item - 1]);
}
int ClipViewPanel::sampleToolsRight() const noexcept {
    return std::max({headerArea().getX() + 72, warpBox().getRight(), fieldBox(Field::SourceTempo).getRight(),
                     sourceTempoFactorBox(true).getRight(), warpModeBox().getRight(), ramBox().getRight(),
                     beatsBox(false).getRight(), beatsBox(true).getRight(), fieldBox(Field::WarpValue).getRight(),
                     fieldBox(Field::WarpFlux).getRight()});
}
juce::Rectangle<int> ClipViewPanel::sampleEditBox() const noexcept {
    if (!others_.empty() || !node_ || !node_->audio || !node_->audio->mediaInfo)
        return {};
    auto area = headerArea().withTrimmedRight(84);
    const auto edit = area.removeFromRight(36).reduced(0, 2);
    const int right = grooveChooser_.isVisible() ? grooveChooser_.getRight() :
        audioLanes() && envelopesTab_.isVisible() ? envelopesTab_.getRight() : sampleToolsRight();
    return edit.getX() >= right + 4 ? edit : juce::Rectangle<int>{};
}
juce::Rectangle<int> ClipViewPanel::sampleMetadataArea() const noexcept {
    const auto header = headerArea();
    const int trimRight = sampleEditBox().isEmpty() ? 84 : 124;
    const int right = grooveChooser_.isVisible() ? grooveChooser_.getRight() :
        audioLanes() && envelopesTab_.isVisible() ? envelopesTab_.getRight() : sampleToolsRight();
    return header.withTrimmedLeft(right + 4 - header.getX()).withTrimmedRight(trimRight);
}
void ClipViewPanel::editSample() {
    if (!node_ || !node_->audio)
        return;
    const auto &settings = root.commandSettings();
    const auto editor = media::pathFromUtf8(settings.get("files.sampleEditor").get<std::string>());
    if (!editor.is_absolute()) {
        root.say("Choose a Sample Editor in Settings > File & Folder.");
        return;
    }
    if (root.playing()) {
        root.say("Stop playback before editing the sample.");
        return;
    }
    const bool copy = settings.get("files.sampleEditorOpens") == "copy";
    if (!root.launchSampleEditor || !root.launchSampleEditor(editor, node_->audio->mediaId, copy))
        root.say("The configured Sample Editor could not be started.");
}
juce::Rectangle<int> ClipViewPanel::sampleNameBox() const noexcept {
    if (!audio() || (others_.empty() &&
                     (!node_ || !node_->audio || !node_->audio->mediaInfo || node_->audio->mediaInfo->originalName.empty())))
        return {};
    const auto area = sampleMetadataArea();
    if (problem_.empty() && area.getWidth() >= 220)
        return area.withWidth(std::min(168, area.getWidth() - 148));
    const auto head = headerArea().withTrimmedLeft(8).withTrimmedRight(84);
    return head.withWidth(std::min(60, head.getWidth()));
}
juce::Rectangle<int> ClipViewPanel::warpModeBox() const noexcept {
    constexpr int width = 84;
    const auto warp = warpBox();
    if (warp.isEmpty())
        return {};
    const auto left = std::max({warp.getRight(), fieldBox(Field::SourceTempo).getRight(),
                                sourceTempoFactorBox(true).getRight()}) + 4;
    if (headerArea().getRight() - left < width + 80) // the grid chooser keeps its right margin
        return {};
    return {left, warp.getY(), width, warp.getHeight()};
}
namespace {
struct SelectedWarpMode {
    std::optional<audio::WarpMode> mode;
    bool any = false, mixed = false;
};
SelectedWarpMode selectedWarpMode(const engine::AudioClipSource &source, const std::vector<ClipLayer> &layers) {
    SelectedWarpMode result;
    const auto inspect = [&](bool warped, std::string_view raw) {
        if (!warped)
            return;
        const auto parsed = audio::parseWarpMode(raw);
        if (!result.any)
            result.mode = parsed;
        else if (result.mode != parsed)
            result.mixed = true;
        result.any = true;
    };
    inspect(source.warpEnabled, source.warpMode);
    for (const auto &layer : layers)
        inspect(layer.warped, layer.warpMode);
    return result;
}
} // namespace
juce::PopupMenu ClipViewPanel::warpModeMenu() const {
    juce::PopupMenu menu;
    if (!node_ || !node_->audio)
        return menu;
    const auto selected = selectedWarpMode(*node_->audio, others_);
    if (!selected.any)
        return menu;
    for (std::size_t i = 0; i < kWarpModeChoices.size(); ++i) {
        menu.addItem(static_cast<int>(i) + 1, kWarpModeLabels[i], true,
                     !selected.mixed && selected.mode == kWarpModeChoices[i].mode);
    }
    return menu;
}
bool ClipViewPanel::chooseWarpMode(int item) {
    if (!audio() || !node_ || !node_->audio || item < 1 || item > static_cast<int>(kWarpModeChoices.size()))
        return false;
    if (!selectedWarpMode(*node_->audio, others_).any)
        return false;
    return setWarp(true, std::nullopt, kWarpModeChoices[static_cast<std::size_t>(item - 1)].mode);
}
juce::Rectangle<int> ClipViewPanel::sourceTempoFactorBox(bool doubleTempo) const noexcept {
    constexpr int width = 23;
    const auto bpm = fieldBox(Field::SourceTempo);
    if (bpm.isEmpty() || headerArea().getWidth() < 333)
        return {};
    return {bpm.getRight() + 3 + (doubleTempo ? width + 2 : 0), bpm.getY(), width, bpm.getHeight()};
}
std::int64_t ClipViewPanel::fieldTicks(Field field) const noexcept {
    if (!details_)
        return 0;
    const auto &d = *details_;
    switch (field) {
    case Field::Start:
        return d.startMarkerTicks;
    case Field::End:
        return endMarkerOf(d);
    case Field::Position:
        return d.loopStartTicks;
    case Field::Length:
        return loopLengthOf(d);
    default:
        return 0;
    }
}
bool ClipViewPanel::loopAvailable() const noexcept {
    return details_ && (details_->kind == "midi" || (node_ && node_->audio && node_->audio->warpEnabled)) &&
           std::all_of(others_.begin(), others_.end(), [](const ClipLayer &layer) {
               return layer.details.kind == "midi" || layer.warped;
           });
}
bool ClipViewPanel::fieldEnabled(Field field) const noexcept {
    if (!details_ || field == Field::None)
        return false;
    if (field == Field::WarpValue || field == Field::WarpFlux)
        return warpControl(field).has_value();
    if (field == Field::Pitch || field == Field::Detune)
        return details_->pitchEnabled &&
               std::all_of(others_.begin(), others_.end(),
                           [](const ClipLayer &layer) { return layer.details.pitchEnabled; });
    return (field != Field::Position && field != Field::Length) || loopAvailable();
}
bool ClipViewPanel::unwarpedTimeField(Field field) const noexcept {
    return (field == Field::Start || field == Field::End) && audio() && node_ && node_->audio && !node_->audio->warpEnabled &&
           std::none_of(others_.begin(), others_.end(), [](const ClipLayer &layer) { return layer.warped; });
}
std::int64_t ClipViewPanel::fieldMilliseconds(Field field) const noexcept {
    const auto pin = field == Field::Start ? node_->contentOffsetNs : node_->sourceEndNs;
    const auto seconds = pin ? static_cast<double>(*pin) * 1e-9 : sample.sourceTicksToSeconds(fieldTicks(field));
    return std::llround(seconds * 1000.);
}
ClipViewPanel::Field ClipViewPanel::fieldAt(juce::Point<int> at) const noexcept {
    for (const auto field : {Field::Start, Field::End, Field::Position, Field::Length, Field::Signature,
                             Field::Transpose, Field::VelocityAmount, Field::VelocityPercent, Field::VelocityLow,
                             Field::VelocityHigh, Field::Voices, Field::RandomAmount, Field::RampStart, Field::RampEnd, Field::ChanceAmount, Field::Deviation,
                             Field::FilterA, Field::FilterB, Field::FilterC, Field::QuantizeAmount, Field::QuantizeSwing,
                             Field::Interval, Field::Stretch, Field::Gain, Field::SourceTempo, Field::WarpValue, Field::WarpFlux,
                             Field::Pitch, Field::Detune})
        if (fieldEnabled(field) && fieldBox(field).contains(at) && (midi() || field != Field::Transpose))
            return field;
    return Field::None;
}
bool ClipViewPanel::commit(TrackEdit edit) {
    repaint();
    if (!edit.refusal.empty()) {
        root.say(std::move(edit.refusal));
        return false;
    }
    if (edit.ops.empty())
        return true;
    if (!finishTool())
        return false;
    if (!root.submitEdits(std::move(edit.ops)))
        return false;
    reread();
    return true;
}
const engine::ClipNode *ClipViewPanel::nodeForEdit(const engine::ClipDetails &clip) const {
    if (clip.id == clip_)
        return node_;
    if (const auto *track = root.reader().findTrack(clip.trackId))
        for (const auto &candidate : track->clips)
            if (candidate && candidate->id == clip.id)
                return candidate.get();
    return nullptr;
}
bool ClipViewPanel::setField(Field field, std::int64_t ticks) {
    return editTimeField(field, ticks);
}
bool ClipViewPanel::editTimeField(Field field, std::optional<std::int64_t> value) {
    if (!details_ || !fieldEnabled(field) ||
        (field != Field::Start && field != Field::End && field != Field::Position && field != Field::Length))
        return false;
    const bool playing = root.playing();
    const auto at = playing ? root.timelineTick() : root.arrangement.geometry.selection.insert;
    const auto *tempo = root.reader().tempo();
    const auto explicitSource = value ? value : (audio() && !playing ? sample.insert() : std::nullopt);
    return commitForAll([&](const engine::ClipDetails &clip) {
        const auto *item = clip.kind == "audio" ? nodeForEdit(clip) : nullptr;
        auto window = ClipWindow::of(clip);
        if (item)
            window.pos = item->posTicks;
        auto ticks = explicitSource.value_or(window.toSource(at));
        if (field == Field::Position)
            return setClipLoop(clip, ticks, loopLengthOf(clip), value ? std::nullopt : std::optional<bool>{true});
        if (field == Field::Length) {
            if (value)
                return setClipLoop(clip, clip.loopStartTicks, ticks);
            const auto start = clip.loopEnabled ? clip.loopStartTicks
                                                : std::max<std::int64_t>(0, ticks - loopLengthOf(clip));
            auto edit = setClipLoop(clip, start, ticks - start, true);
            if (!edit.ops.empty())
                edit.ops.front().label = "Set Loop Length";
            return edit;
        }
        const bool start = field == Field::Start;
        if (!item || !item->audio || item->audio->warpEnabled)
            return start ? setClipStart(clip, ticks) : setClipEnd(clip, ticks);

        // Physical pins can predate a tempo change. Convert at each clip's
        // own origin and leave validation against the opposite pin to the op.
        const auto toTicks = [&](double seconds) {
            return tempo ? tempo->secondsToTicks(tempo->ticksToSeconds(window.pos) + seconds) - window.pos
                         : static_cast<std::int64_t>(std::llround(seconds * (2. * textproj::kPPQ)));
        };
        if (explicitSource && unwarpedTimeField(field) && item != node_)
            ticks = toTicks(sample.sourceTicksToSeconds(*explicitSource));
        if (!explicitSource && item->contentOffsetNs && tempo)
            ticks = toTicks(static_cast<double>(*item->contentOffsetNs) * 1e-9 +
                            (tempo->ticksToSeconds(at) - tempo->ticksToSeconds(window.pos)));
        const auto pin = start ? item->contentOffsetNs : item->sourceEndNs;
        const auto current = pin ? toTicks(static_cast<double>(*pin) * 1e-9)
                                 : start ? clip.startMarkerTicks : endMarkerOf(clip);
        TrackEdit edit;
        if (ticks != current)
            edit.ops.push_back(track_edits_detail::op(start ? "clip.setStartMarker" : "clip.setEndMarker",
                                                      {{"id", clip.id}, {"ticks", ticks}}, start ? "Set Clip Start" : "Set Clip End"));
        return edit;
    });
}
namespace {
int clipPitchCents(const engine::ClipDetails &clip) noexcept {
    const auto pitch = clip.transposeSemis.value_or(0.);
    return std::isfinite(pitch) ? static_cast<int>(std::lround(100. * std::clamp(pitch, -48., 48.))) : 0;
}
int clipPitchPart(const engine::ClipDetails &clip, ClipViewPanel::Field field, int deltaCents = 0) noexcept {
    const int cents = std::clamp(clipPitchCents(clip) + deltaCents, -kPitchLimitCents, kPitchLimitCents);
    const int semis = (cents + (cents < 0 ? -50 : 50)) / 100;
    return field == ClipViewPanel::Field::Pitch ? semis : cents - semis * 100;
}
} // namespace
void ClipViewPanel::previewFieldDrag(double amount) {
    const int steps = static_cast<int>(amount);
    if (!others_.empty() && (pressed_ == Field::Gain || pressed_ == Field::Pitch || pressed_ == Field::Detune)) {
        const bool gain = pressed_ == Field::Gain;
        const double limit = gain ? kClipGainLimitDb : kPitchLimitCents;
        const int unit = pressed_ == Field::Pitch ? 100 : 1;
        // After every selected clip reaches the same limit, the selection moves
        // together, including motion back past the point where the drag started.
        if (sharedDragValue_) {
            const double next = *sharedDragValue_ + (gain ? amount - dragAmount_ : (steps - dragSteps_) * unit);
            sharedDragValue_ = std::clamp(next, -limit, limit);
        } else {
            const double delta = gain ? amount : static_cast<double>(steps) * unit;
            const auto moved = [&](const engine::ClipDetails &clip) {
                return (gain ? clip.gainDb : static_cast<double>(clipPitchCents(clip))) + delta;
            };
            double low = moved(*details_), high = low;
            for (const auto &layer : others_) {
                const double value = moved(layer.details);
                low = std::min(low, value);
                high = std::max(high, value);
            }
            if (low >= limit)
                sharedDragValue_ = limit;
            else if (high <= -limit)
                sharedDragValue_ = -limit;
        }
    }
    dragged_ = true;
    dragAmount_ = amount;
    dragSteps_ = steps;
    if (pressed_ == Field::Gain)
        draggedGainText_ = clipGainText(draggedGain());
    repaint();
}
bool ClipViewPanel::setGain(double db, bool relative) {
    if (!audio())
        return false;
    repaint(fieldBox(Field::Gain));
    return commitForAll([db, relative](const engine::ClipDetails &clip) {
        const double target = std::clamp(relative ? clip.gainDb + db : db, -kClipGainLimitDb, kClipGainLimitDb);
        TrackEdit edit;
        if (std::abs(target - clip.gainDb) >= 1e-6)
            edit.ops.push_back(track_edits_detail::op("clip.setGain", {{"id", clip.id}, {"gain", target}}, "Set Clip Gain"));
        return edit;
    });
}
int ClipViewPanel::pitchPart(Field field, bool preview) const noexcept {
    const int delta = preview && dragged_ && (pressed_ == Field::Pitch || pressed_ == Field::Detune)
                          ? std::clamp(dragSteps_, -kPitchLimitCents, kPitchLimitCents) *
                                (pressed_ == Field::Pitch ? 100 : 1)
                          : 0;
    if (preview && sharedDragValue_ && (pressed_ == Field::Pitch || pressed_ == Field::Detune))
        return clipPitchPart(*details_, field, static_cast<int>(*sharedDragValue_) - clipPitchCents(*details_));
    return clipPitchPart(*details_, field, delta);
}
bool ClipViewPanel::setPitch(Field field, int value, bool relative, bool absoluteCents) {
    if (!fieldEnabled(field))
        return false;
    const int fieldValue = std::clamp(value, -kPitchLimitCents, kPitchLimitCents);
    repaint();
    return commitForAll([field, fieldValue, relative, absoluteCents](const engine::ClipDetails &clip) {
        const int current = clipPitchCents(clip);
        const int semis = (current + (current < 0 ? -50 : 50)) / 100;
        const int cents = current - semis * 100;
        const int next = absoluteCents ? fieldValue
                       : relative ? current + fieldValue * (field == Field::Pitch ? 100 : 1)
                                  : field == Field::Pitch ? fieldValue * 100 + cents : semis * 100 + fieldValue;
        const double pitch = std::clamp(next, -kPitchLimitCents, kPitchLimitCents) / 100.;
        TrackEdit edit;
        if (!clip.transposeSemis || std::abs(pitch - *clip.transposeSemis) >= 1e-6)
            edit.ops.push_back(
                track_edits_detail::op("audioClip.setTranspose", {{"id", clip.id}, {"semitones", pitch}}, "Set Clip Pitch"));
        return edit;
    });
}
double ClipViewPanel::draggedGain() const noexcept {
    return sharedDragValue_.value_or(std::clamp(details_->gainDb + dragAmount_, -kClipGainLimitDb, kClipGainLimitDb));
}
bool ClipViewPanel::typeField(Field field, const juce::String &typed) {
    if (!details_)
        return false;
    if (field == Field::Name)
        return rename(typed);
    if (const auto control = warpControl(field)) {
        const auto number = decimal::parseEntry(typed.trim().toStdString());
        if (!number || !(*number >= control->low && *number <= control->high) ||
            (control->wholeSteps && std::round(*number) != *number))
            return false;
        return *number == control->value || commitWarpValue(control->key, *number);
    }
    if (field == Field::SourceTempo) {
        const auto bpm = decimal::parseEntry(typed.trim().toStdString());
        if (!bpm || !(*bpm > 0 && *bpm < 1000)) {
            root.say("Type a source BPM greater than 0 and below 1000.");
            return false;
        }
        return setWarp(true, *bpm);
    }
    if (field == Field::Gain) {
        auto raw = typed.trim();
        if (raw.endsWithIgnoreCase("dB"))
            raw = raw.dropLastCharacters(2).trimEnd();
        const auto value = raw.toStdString();
        std::string_view number(value);
        if (number.starts_with('+') && !number.starts_with("+-"))
            number.remove_prefix(1);
        const auto db = decimal::parseEntry(number);
        if (!db) {
            root.say("Type a gain in dB, for example -6.5.");
            return false;
        }
        return setGain(*db);
    }
    if (field == Field::Pitch || field == Field::Detune) {
        auto raw = typed.trim();
        const char *unit = field == Field::Pitch ? "st" : "ct";
        if (raw.endsWithIgnoreCase(unit))
            raw = raw.dropLastCharacters(2).trimEnd();
        if (raw.startsWithChar('+') && !raw.startsWith("+-"))
            raw = raw.substring(1);
        const auto number = raw.toStdString();
        const auto end = number.data() + number.size();
        int pitch = 0;
        const auto parsed = std::from_chars(number.data(), end, pitch);
        if (parsed.ec != std::errc{} || parsed.ptr != end) {
            root.say(field == Field::Pitch ? "Type a whole number of semitones." : "Type a whole number of cents.");
            return false;
        }
        return setPitch(field, pitch, false);
    }
    const auto text = typed.toStdString();
    {
        int low = 0, high = 0;
        if (auto *value = plainField(field, &low, &high)) {
            auto trimmed = typed.trim().upToFirstOccurrenceOf(" ", false, false);
            if (field == Field::ChanceAmount || field == Field::VelocityPercent || field == Field::QuantizeAmount || field == Field::QuantizeSwing)
                trimmed = trimmed.trimCharactersAtEnd("%");
            if (trimmed.isEmpty() || !trimmed.containsOnly("+-0123456789") || trimmed.lastIndexOfAnyOf("+-") > 0 ||
                trimmed.length() > 5 || !trimmed.containsAnyOf("0123456789")) {
                root.say("Type a whole number.");
                return false;
            }
            *value = std::clamp(trimmed.getIntValue(), low, high);
            repaint();
            numberChanged(field, true);
            return true;
        }
    }
    if (field == Field::Stretch) {
        const auto trimmed = typed.trim().upToFirstOccurrenceOf(" ", false, false).upToFirstOccurrenceOf("%", false, false);
        if (trimmed.isEmpty() || !trimmed.containsOnly("0123456789") || trimmed.length() > 4) {
            root.say("Type a stretch in per cent: 150.");
            return false;
        }
        return stretch(trimmed.getIntValue());
    }
    if (field == Field::Transpose) {
        const auto trimmed = typed.trim().upToFirstOccurrenceOf(" ", false, false);
        if (trimmed.isEmpty() || !trimmed.containsOnly("+-0123456789") || trimmed.lastIndexOfAnyOf("+-") > 0 ||
            trimmed.length() > 4 || !trimmed.containsAnyOf("0123456789")) {
            root.say("Type a transposition in semitones: 12 or -7.");
            return false;
        }
        return transpose(trimmed.getIntValue());
    }
    if (field == Field::Signature) {
        const auto signature = parseSignature(text);
        if (!signature) {
            root.say("Type a time signature as 3/4.");
            return false;
        }
        return commitForAll([&](const engine::ClipDetails &clip) { return setClipSignature(clip, signature->first, signature->second); });
    }
    if (field == Field::Length) {
        const auto length = parseBarsBeats(text);
        if (!length) {
            root.say("Type a length as bars, beats and sixteenths: 2.0.0.");
            return false;
        }
        return setField(field, ticksOf(*length, meter_));
    }
    if (unwarpedTimeField(field)) {
        const auto milliseconds = parseSourceClock(typed.trim());
        if (!milliseconds) {
            root.say("Type a source time in minutes, seconds and milliseconds: 0:01.250.");
            return false;
        }
        if (others_.empty() && *milliseconds == fieldMilliseconds(field))
            return true;
        return setField(field, sample.sourceSecondsToTicks(static_cast<double>(*milliseconds) * .001));
    }
    // A position: bar, beat and sixteenth from 1, in the clip's own time.
    const BeatGrid grid(beatOrigin(), meter_);
    auto position = parsePosition(text, grid.bars != 0);
    if (position)
        position->bar += grid.bars;
    const auto tick = position ? tickOf(*position, clipMeters_) : std::optional<std::int64_t>{};
    if (!tick || *tick < grid.padding) {
        root.say("Type a position as bar, beat and sixteenth: 1.1.1.");
        return false;
    }
    return setField(field, *tick - grid.padding);
}
bool ClipViewPanel::setFieldHere(Field field) {
    // Set uses each clip's source time at the same playhead (manual 8.2.1).
    return editTimeField(field, std::nullopt);
}
std::vector<std::int64_t> ClipViewPanel::shownClips() const {
    std::vector<std::int64_t> ids;
    if (details_)
        ids.push_back(details_->id);
    for (const auto &layer : others_)
        ids.push_back(layer.details.id);
    return ids;
}
bool ClipViewPanel::commitForAll(const std::function<TrackEdit(const engine::ClipDetails &)> &build) {
    if (!details_)
        return false;
    auto all = build(*details_);
    if (all.refusal.empty())
        for (const auto &layer : others_) {
            auto part = build(layer.details);
            if (!part.refusal.empty())
                return commit(std::move(part));
            for (auto &o : part.ops) {
                // The step is named for the edit, whichever clip's op comes first.
                all.ops.push_back(std::move(o));
            }
        }
    return commit(std::move(all));
}
juce::PopupMenu ClipViewPanel::titleMenu() const {
    juce::PopupMenu menu, colours;
    menu.addItem(1, "Rename");
    if (root.grooves.available) menu.addItem(AppCommands::ExtractGroove,"Extract Groove");
    for (int i = 0; i < kTitleColours; ++i) {
        juce::PopupMenu::Item item("Color " + juce::String(i + 1));
        item.itemID = 100 + i;
        item.isTicked = details_ && details_->color && *details_->color == i;
        auto swatch = std::make_unique<juce::DrawableRectangle>();
        swatch->setRectangle(juce::Parallelogram<float>(juce::Rectangle<float>(0.f, 0.f, 14.f, 14.f)));
        swatch->setFill(look::paletteColour(i));
        item.image = std::move(swatch);
        colours.addItem(std::move(item));
    }
    menu.addSubMenu("Color", colours);
    if (audio() && node_ && node_->audio && root.saveSampleDefaults) {
        menu.addSeparator();
        menu.addItem(kSaveSampleDefaults, "Save Default Clip");
    }
    menu.addSeparator();
    menu.addItem(2, "Arrange Clip View Panels Automatically", true, arrangement_ == Panels::Automatic);
    menu.addItem(3, "Fold", true, panelsFolded_);
    return menu;
}
bool ClipViewPanel::chooseTitleItem(int item) {
    if (item == AppCommands::ExtractGroove) return finishTool() && root.grooves.extract(clip_);
    if (!details_)
        return false;
    if (item == 1) {
        openEditor(Field::Name);
        return true;
    }
    if (item == 2) {
        // Ticked, the height decides; unticked, the panels stay as they stand now.
        arrange(arrangement_ != Panels::Automatic ? Panels::Automatic : panelsVertical() ? Panels::Vertical : Panels::Horizontal);
        return true;
    }
    if (item == 3) {
        foldPanels(!panelsFolded_);
        return true;
    }
    if (item == kSaveSampleDefaults && audio() && node_ && node_->audio && root.saveSampleDefaults) {
        std::string why;
        const bool saved = root.saveSampleDefaults(node_->id, why);
        root.say(saved ? "Saved default clip settings for this sample." : std::move(why));
        return saved;
    }
    return item >= 100 && item < 100 + kTitleColours && recolour(item - 100);
}
bool ClipViewPanel::rename(const juce::String &name) {
    const auto text = name.trim().toStdString();
    return commitForAll([&](const engine::ClipDetails &clip) { return renameClip(clip, text); });
}
bool ClipViewPanel::recolour(int colour) {
    return commitForAll([colour](const engine::ClipDetails &clip) { return recolourClip(clip, colour); });
}
bool ClipViewPanel::toggleLoop() {
    if (!details_ || !loopAvailable())
        return false;
    // Every shown clip takes the state the edited clip is switched to.
    const bool on = !details_->loopEnabled;
    return commitForAll([on](const engine::ClipDetails &clip) { return clip.loopEnabled == on ? TrackEdit{} : toggleClipLoop(clip); });
}
bool ClipViewPanel::toggleWarp() {
    return node_ && node_->audio && setWarp(!node_->audio->warpEnabled);
}
bool ClipViewPanel::setWarp(bool enabled, std::optional<double> sourceBpm,
                            std::optional<audio::WarpMode> requestedMode) {
    if (!audio() || !node_ || !node_->audio)
        return false;
    clip_edit::WarpOptions options;
    options.enabled = enabled;
    options.analysis.sourceBpm = sourceBpm;
    options.shortSamplePolicy = library::sampleWarpPolicyFromSettings(root.commandSettings().stored());
    const auto snapshot = root.current();
    clip_edit::PreparedEdit batch;
    std::vector<decltype(batch.options.beforeCommit)> checks;
    const auto prepare = [&](const engine::ClipDetails &clip) {
        const auto *item = nodeForEdit(clip);
        if (!item || !item->audio)
            return false;
        const auto mode = audio::parseWarpMode(item->audio->warpMode);
        if (requestedMode) {
            if (!item->audio->warpEnabled || mode == requestedMode)
                return true;
            options.mode = *requestedMode;
        } else {
            if (item->audio->warpEnabled == enabled && !sourceBpm)
                return true;
            options.mode = mode.value_or(audio::WarpMode::Beats);
        }
        if (snapshot && snapshot->tempo)
            options.analysis.tempoHint = snapshot->tempo->bpmAt(item->posTicks);
        auto part = clip_edit::prepareSetWarp(root.editStore(), clip.id, options, root.editRate());
        if (!part.ok) {
            root.say(std::move(part.error));
            return false;
        }
        if (part.options.beforeCommit)
            checks.push_back(std::move(part.options.beforeCommit));
        if (!batch.ok) {
            batch = std::move(part);
        } else {
            if (batch.sourceFile != part.sourceFile || batch.options.expectHead != part.options.expectHead)
                return false;
            for (auto &request : part.requests)
                batch.requests.push_back(std::move(request));
        }
        return true;
    };
    if (!prepare(*details_))
        return false;
    for (const auto &layer : others_)
        if (!prepare(layer.details))
            return false;
    if (!batch.ok)
        return true;
    // Recheck every source inside the same transaction, even for Warp off.
    batch.options.beforeCommit = [checks = std::move(checks)](auto &db, auto txn, auto &error) {
        for (const auto &verify : checks)
            if (!verify(db, txn, error))
                return false;
        return true;
    };
    return root.commitEdit(std::move(batch));
}
juce::String ClipViewPanel::fieldText(Field field) {
    if (const auto control = warpControl(field))
        return juce::String(control->value, 2);
    if (unwarpedTimeField(field))
        return sourceClockText(fieldMilliseconds(field));
    if (field == Field::Name)
        return juce::String(details_->name);
    if (const auto *value = plainField(field))
        return juce::String(*value);
    switch (field) {
    case Field::Start:
    case Field::End:
    case Field::Position:
        return positionText(fieldTicks(field), clipMeters_, beatOrigin()).removeCharacters(" ");
    case Field::Length:
        return lengthText(fieldTicks(field), meter_).removeCharacters(" ");
    case Field::Signature:
        if (readings().signature == "*")
            return "*";
        return juce::String(meter_.numerator) + "/" + juce::String(meter_.denominator);
    case Field::Transpose:
        return "0";
    case Field::Stretch:
        return "100";
    case Field::Gain:
        if (sharedDragValue_ && pressed_ == field)
            return juce::String(*sharedDragValue_, 2);
        return gainText_ == "*" ? gainText_ : juce::String(details_->gainDb, 2);
    case Field::Pitch:
    case Field::Detune:
        if (sharedDragValue_ && (pressed_ == Field::Pitch || pressed_ == Field::Detune))
            return juce::String(pitchPart(field, true));
        if (std::any_of(others_.begin(), others_.end(), [&](const ClipLayer &layer) {
                return clipPitchPart(layer.details, field) != pitchPart(field);
            }))
            return "*";
        return juce::String(pitchPart(field));
    case Field::SourceTempo: {
        const auto bpm = sample.sourceBpm();
        return bpm > 0 ? juce::String(bpm, 2) : juce::String();
    }
    default:
        return {};
    }
}
void ClipViewPanel::openEditor(Field field, int part, juce::juce_wchar first) {
    // A field of a scrolled column comes whole into view before it opens.
    if (const auto view = columnArea(), box = fieldBox(field); !view.isEmpty() && field != Field::Name && !box.isEmpty() && box.getRight() <= view.getRight()) {
        if (box.getY() < view.getY() + 2)
            scrollColumn(columnScroll() - (view.getY() + 2 - box.getY()));
        else if (box.getBottom() > view.getBottom() - 2)
            scrollColumn(columnScroll() + box.getBottom() - (view.getBottom() - 2));
    }
    editing_ = field;
    editPart_ = part;
    editorGeneration_ = root.projectViewGeneration();
    editorReading_ = fieldText(field);
    editor_.setBounds(fieldBox(field));
    editor_.setJustification(field == Field::Name ? juce::Justification::centredLeft : juce::Justification::centredRight);
    editor_.setText(first == 0 ? editorReading_ : juce::String::charToString(first), false);
    editor_.setVisible(true);
    focusIfShowing(editor_);
    if (first == 0)
        editor_.selectAll();
    else
        editor_.moveCaretToEnd();
}
void ClipViewPanel::closeEditor() {
    editing_ = Field::None;
    editor_.setVisible(false);
}
bool ClipViewPanel::FieldEditor::keyPressed(const juce::KeyPress &key) {
    if (key == juce::KeyPress::returnKey || key == juce::KeyPress::escapeKey) {
        const auto finish = key == juce::KeyPress::returnKey ? onReturnKey : onEscapeKey;
        if (finish)
            finish();
        return true;
    }
    return owner_.stepEditedField(key) || juce::TextEditor::keyPressed(key);
}
bool ClipViewPanel::stepEditedField(const juce::KeyPress &key) {
    const auto code = key.getKeyCode();
    if (code != juce::KeyPress::upKey && code != juce::KeyPress::downKey)
        return false;
    const auto field = editing_;
    const auto mods = key.getModifiers();
    if (mods.withoutFlags(juce::ModifierKeys::shiftModifier).isAnyModifierKeyDown() ||
        !details_ || field == Field::None || field == Field::Name ||
        editor_.getText() != editorReading_)
        return false;
    if (auto &slider = valueFields_[static_cast<std::size_t>(field)])
        slider->stepBy(editPart_, (code == juce::KeyPress::upKey ? 1. : -1.) * ValueSlider::fineScale(mods));
    // Leave the editor on the same part for repeated keys or subsequent typing.
    if (editing_ == field && details_) {
        editorGeneration_ = root.projectViewGeneration();
        editorReading_ = fieldText(field);
        editor_.setText(editorReading_, false);
        editor_.selectAll();
    }
    return true;
}
void ClipViewPanel::showTitleMenu(const juce::PopupMenu::Options &options) {
    juce::Component::SafePointer<ClipViewPanel> safe(this);
    titleMenu().showMenuAsync(options.withTargetComponent(this), [safe](int item) {
        if (safe != nullptr && item > 0)
            safe->chooseTitleItem(item);
    });
}
bool ClipViewPanel::keyPressed(const juce::KeyPress &key) {
    if (toolsTab_ >= 3 && midi() && midiTools_ && midiTools_->keyPressed(key)) return true;
    if (!details_ || !hasKeyboardFocus(false))
        return false;
    if (key == juce::KeyPress(juce::KeyPress::F10Key, juce::ModifierKeys::shiftModifier, 0)) {
        showTitleMenu(juce::PopupMenu::Options{}.withTargetScreenArea(localAreaToGlobal(titleArea())));
        return true;
    }
    return false;
}
void ClipViewPanel::mouseDown(const juce::MouseEvent &e) {
    closeEditor();
    if (details_ && e.mods.isPopupMenu() && titleArea().contains(e.getPosition())) {
        showTitleMenu(juce::PopupMenu::Options{}.withMousePosition());
        return;
    }
    if (!details_ || e.mods.isPopupMenu())
        return;
    const auto at = e.getPosition();
    // If any selected clip is active, the activator switches the group off (manual 8.1.1.1).
    if (activatorArea().expanded(2).contains(at)) {
        const bool mute = !details_->muted || std::any_of(others_.begin(), others_.end(), [](const ClipLayer &layer) {
            return !layer.details.muted;
        });
        commitForAll([mute](const engine::ClipDetails &clip) {
            TrackEdit edit;
            if (clip.muted != mute)
                edit.ops.push_back(track_edits_detail::op("clip.setMute", {{"id", clip.id}, {"muted", mute}},
                                                        mute ? "Deactivate Clip" : "Activate Clip"));
            return edit;
        });
        return;
    }
    if (const auto thumb = scrollThumb(); !thumb.isEmpty() && columnArea().contains(at) && at.x >= thumb.getX() - 2 && at.x < thumb.getRight()) {
        // On the thumb a drag moves the column; above or below it a click turns a page.
        if (at.y < thumb.getY() || at.y >= thumb.getBottom()) {
            scrollColumn(columnScroll() + (at.y < thumb.getY() ? -1 : 1) * columnArea().getHeight());
        } else {
            thumbDrag_ = true;
            thumbFrom_ = thumbLastY_ = at.y;
            thumbScroll_ = columnScroll();
        }
        return;
    }
    // Scrolled, the title covers what lies under it.
    if (columnScroll() > 0 && titleArea().contains(at))
        return;
    if (panelsEdge().contains(at)) {
        edgeDrag_ = true;
        edgeFrom_ = at.x;
        return;
    }
    if (sampleEditBox().contains(at)) {
        editSample();
        return;
    }
    if (others_.empty() && sampleNameBox().contains(at)) {
        std::string error;
        auto path = media::mediaPathForBrowser(root.editStore(), node_->audio->mediaId, error);
        if (path.empty()) {
            root.say("The sample could not be revealed: " + error);
        } else if (!root.state().panels.find(Panel::Browser)->collapsed || root.command(AppCommands::ToggleBrowser)) {
            root.browser.revealSample(std::move(path));
            focusIfShowing(root.browser.list);
        }
        return;
    }
    for (const auto field : {Field::Start, Field::End, Field::Position, Field::Length})
        if (setBox(field).contains(at)) {
            setFieldHere(field);
            return;
        }
    if (warpBox().contains(at)) {
        toggleWarp();
        return;
    }
    for (const auto loop : {false, true}) {
        if (const auto box = beatsBox(loop); box.contains(at)) {
            juce::Component::SafePointer<ClipViewPanel> safe(this);
            beatsMenu(loop).showMenuAsync(
                juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(box)),
                [safe, clip = clip_, loop](int item) {
                    if (item > 0 && safe != nullptr && safe->clip() == clip)
                        safe->chooseBeats(loop, item);
                });
            return;
        }
    }
    if (ramBox().contains(at)) {
        // As with Loop, the primary clip sets the direction for the whole selection.
        const bool ram = !*node_->audio->ramMode;
        TrackEdit edit;
        const auto addRam = [&](std::int64_t id) {
            edit.ops.push_back(track_edits_detail::op("audioClip.setRam", {{"id", id}, {"ram", ram}}, "Set RAM Mode"));
        };
        addRam(clip_);
        for (const auto &layer : others_)
            if (*layer.ramMode != ram)
                addRam(layer.details.id);
        commit(std::move(edit));
        return;
    }
    if (const auto mode = warpModeBox(); mode.contains(at)) {
        const bool anyWarped = node_->audio->warpEnabled ||
                               std::any_of(others_.begin(), others_.end(), [](const ClipLayer &layer) { return layer.warped; });
        if (anyWarped) {
            juce::Component::SafePointer<ClipViewPanel> safe(this);
            warpModeMenu().showMenuAsync(
                juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(mode)),
                [safe, clip = clip_](int item) {
                    if (item > 0 && safe != nullptr && safe->clip() == clip)
                        safe->chooseWarpMode(item);
                });
        }
        return;
    }
    for (const bool doubleTempo : {false, true}) {
        if (sourceTempoFactorBox(doubleTempo).contains(at)) {
            const auto bpm = sample.sourceBpm() * (doubleTempo ? 2. : .5);
            if (bpm > 0 && bpm < 1000)
                setWarp(true, bpm);
            return;
        }
    }
    if (loopBox().contains(at)) {
        toggleLoop();
        return;
    }
    for (int tab = 0; tab < kToolTabs; ++tab)
        if (tabBox(tab).contains(at)) {
            setToolsTab(tab);
            return;
        }
    const auto selector = laneSelectorBox();
    if (selector.contains(at)) {
        juce::PopupMenu menu;
        menu.addItem(1,"Velocity",true,notes.velocityLane_);
        menu.addItem(2,"Chance",true,notes.chanceLane_);
        juce::Component::SafePointer<ClipViewPanel> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(localAreaToGlobal(selector)), [safe](int item) {
            if (safe && item) {
                auto& editor = safe->notes;
                editor.showNoteLanes(editor.velocityLane_ != (item == 1),editor.chanceLane_ != (item == 2));
            }
        });
        return;
    }
    if (!selector.isEmpty() && selector.translated(-17,0).contains(at)) {
        notes.setLaneHeight(notes.laneHeight() ? 0 : NoteEditor::kVelocityHeight);
        if (!notes.velocityLane_ && !notes.chanceLane_) notes.showNoteLanes(true,false);
        repaint();
        return;
    }
    if (chanceControl(0).contains(at)) {
        randomizeChance();
        return;
    }
    for (int item : {NoteEditor::kPlayAll,NoteEditor::kPlayOne,NoteEditor::kUngroupNotes})
        if (chanceControl(item).contains(at)) {
            if (finishTool()) notes.groupNotes(item);
            return;
        }
    if (randomizeBox().contains(at)) {
        randomize();
        return;
    }
    if (!envelopesShown() && findBox().contains(at)) {
        showFilters(!filtersShown_);
        return;
    }
    if (gridBox().contains(at)) {
        juce::Component::SafePointer<ClipViewPanel> safe(this);
        gridMenu().showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(gridBox())),
                                 [safe](int item) {
                                     if (safe != nullptr && item > 0)
                                         safe->chooseGrid(item);
                                 });
        return;
    }
    if (midi() && envelopesShown() && headerArea().contains(at))
        return;
    if (coloursBox().contains(at)) {
        juce::Component::SafePointer<ClipViewPanel> safe(this);
        coloursMenu().showMenuAsync(
            juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(coloursBox())),
            [safe](int item) {
                if (safe != nullptr && item > 0)
                    safe->chooseColours(item);
            });
        return;
    }
    if (durationBox().contains(at)) {
        juce::Component::SafePointer<ClipViewPanel> safe(this);
        durationMenu().showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(durationBox())),
                                     [safe](int item) {
                                         if (safe != nullptr && item > 0)
                                             safe->chooseDuration(item);
                                     });
        return;
    }
    if (quantizeChooserBox().contains(at)) {
        juce::Component::SafePointer<ClipViewPanel> safe(this);
        quantizeMenu().showMenuAsync(
            juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(quantizeChooserBox())),
            [safe](int item) {
                if (safe != nullptr && item > 0)
                    safe->chooseQuantize(item);
            });
        return;
    }
    if (quantizeStartBox().contains(at)) {
        quantizeStarts = !quantizeStarts;
        repaint();
        keepSettings();
        return;
    }
    if (quantizeEndBox().contains(at)) {
        quantizeEnds = !quantizeEnds;
        repaint();
        keepSettings();
        return;
    }
    if (filterChooserBox().contains(at)) {
        juce::Component::SafePointer<ClipViewPanel> safe(this);
        filterMenu().showMenuAsync(
            juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(filterChooserBox())),
            [safe](int item) {
                if (safe != nullptr && item > 0)
                    safe->chooseFilter(item);
            });
        return;
    }
    for (int i = 0; i < filterToggleCount(); ++i)
        if (filterToggleBox(i).contains(at)) {
            clickFilterToggle(i);
            return;
        }
    if (filterInvertBox().contains(at)) {
        toggleFilterInvert();
        return;
    }
    if (filterSelectBox().contains(at)) {
        applyFilter();
        return;
    }
    if (foldBox().contains(at)) {
        notes.setFold(!notes.folded());
        repaint();
        return;
    }
    if (drawBox().contains(at)) {
        root.command(AppCommands::DrawMode);
        return;
    }
    if (trimBox().contains(at)) {
        notes.setTrimMode(!notes.trimMode());
        return;
    }
    if (focusBox().contains(at)) {
        setFocus(!focus_);
        return;
    }
    if (scaleFoldBox().contains(at)) {
        notes.chooseContextItem(NoteEditor::kFoldToScale);
        return;
    }
    if (highlightBox().contains(at)) {
        notes.chooseContextItem(NoteEditor::kHighlightScale);
        return;
    }
    if (scaleModeBox().contains(at)) {
        toggleScaleMode();
        return;
    }
    for (int index = 0; index < 3; ++index) {
        const auto box = programBox(index);
        if (!box.contains(at))
            continue;
        const int selected = programValue(index);
        juce::PopupMenu menu;
        for (int value = 0; value <= 128; ++value)
            menu.addItem(value + 1, programText(value), true, selected == value);
        juce::Component::SafePointer<ClipViewPanel> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(box)),
                           [safe, index, clip = clip_](int item) {
                               if (safe != nullptr && item > 0 && safe->clip() == clip)
                                   safe->chooseProgram(index, item - 1);
                           });
        return;
    }
    if (scaleRootBox().contains(at) || scaleNameBox().contains(at)) {
        showScaleMenu(scaleRootBox().contains(at));
        return;
    }
    for (const auto tool : kTools)
        if (toolBox(tool).contains(at)) {
            runTool(tool);
            return;
        }
    if (chordBox().contains(at)) {
        juce::Component::SafePointer<ClipViewPanel> safe(this);
        chordMenu().showMenuAsync(
            juce::PopupMenu::Options().withTargetComponent(this).withTargetScreenArea(localAreaToGlobal(chordBox())),
            [safe](int item) {
                if (safe != nullptr && item > 0)
                    safe->chooseChord(item);
            });
        return;
    }
}
void ClipViewPanel::mouseDrag(const juce::MouseEvent &e) {
    if (edgeDrag_) {
        // Past a short pull the panels change places: to the left they stack, to the right they
        // stand side by side. The pull is counted anew from there, so it can be taken back.
        const int pulled = e.x - edgeFrom_;
        if (pulled <= -kEdgePull || pulled >= kEdgePull) {
            arrange(pulled < 0 ? Panels::Vertical : Panels::Horizontal);
            edgeFrom_ = e.x;
        }
        return;
    }
    if (thumbDrag_) {
        thumbLastY_ = e.y;
        if (const int room = columnArea().getHeight() - scrollThumb().getHeight(); room > 0)
            scrollColumn(thumbScroll_ + (e.y - thumbFrom_) * columnScrollLimit() / room);
        return;
    }
}
std::int64_t ClipViewPanel::adjustedTicks(Field field, int part, int steps) const noexcept {
    if (unwarpedTimeField(field))
        return sample.sourceSecondsToTicks(static_cast<double>(adjustedMilliseconds(field, part, steps)) * .001);
    const std::int64_t beat = meter_.denominator == 0 ? 0 : textproj::kWhole / meter_.denominator;
    const std::int64_t unit = part == 0 ? meter_.barTicks() : part == 1 ? beat : textproj::kPPQ / 4;
    const auto tick = fieldTicks(field), delta = steps * unit;
    if (delta > 0 && tick > std::numeric_limits<std::int64_t>::max() - delta)
        return std::numeric_limits<std::int64_t>::max();
    if (delta < 0 && tick < std::numeric_limits<std::int64_t>::min() - delta)
        return std::numeric_limits<std::int64_t>::min();
    return tick + delta;
}
std::int64_t ClipViewPanel::adjustedMilliseconds(Field field, int part, int steps) const noexcept {
    constexpr std::int64_t units[] = {60000, 1000, 1};
    return std::max<std::int64_t>(0, fieldMilliseconds(field) + steps * units[part]);
}
std::pair<std::int64_t, std::int64_t> ClipViewPanel::adjustedSignature(int part, int steps) const noexcept {
    std::int64_t numerator = meter_.numerator, denominator = meter_.denominator;
    if (part == 0)
        numerator = std::clamp<std::int64_t>(numerator + steps, 1, 99);
    else {
        int at = 2;
        for (int i = 0; i < 5; ++i)
            if (kDenominators[i] == denominator)
                at = i;
        denominator = kDenominators[std::clamp(at + steps, 0, 4)];
    }
    return {numerator, denominator};
}
void ClipViewPanel::adjustField(Field field, int part, double amount) {
    if (amount == 0.)
        return;
    if (const auto control = warpControl(field)) {
        const double next = std::clamp(control->value + amount, control->low, control->high);
        if (next != control->value)
            commitWarpValue(control->key, next);
        return;
    }
    const int steps = static_cast<int>(amount);
    if (int low = 0, high = 0; auto *value = plainField(field, &low, &high)) {
        *value = std::clamp(*value + steps, low, high);
        repaint();
        numberChanged(field, false);
    } else if (field == Field::Gain) {
        setGain(amount, true);
    } else if (field == Field::SourceTempo) {
        const auto bpm = sample.sourceBpm();
        const auto *tempo = root.reader().tempo();
        const auto fallback = tempo ? tempo->bpmAt(details_->posTicks.value_or(0)) : 120.;
        setWarp(true, std::clamp((bpm > 0. ? bpm : fallback) + amount, .01, 999.99));
    } else if (field == Field::Pitch || field == Field::Detune) {
        setPitch(field, steps, true);
    } else if (field == Field::Transpose) {
        transpose(steps);
    } else if (field == Field::Stretch) {
        stretch(std::clamp(100 + 5 * steps, 10, 1000));
    } else if (field == Field::Signature) {
        const auto signature = adjustedSignature(part, steps);
        commitForAll([&](const engine::ClipDetails &clip) { return setClipSignature(clip, signature.first, signature.second); });
    } else {
        setField(field, adjustedTicks(field, part, steps));
    }
}
bool ClipViewPanel::resetField(Field field) {
    if (const auto control = warpControl(field))
        return control->value == control->initial || commitWarpValue(control->key, control->initial);
    if (!details_ || !fieldEnabled(field))
        return true;
    if (int low = 0, high = 0; auto *value = plainField(field, &low, &high)) {
        int initial = low;
        switch (field) {
        case Field::VelocityAmount: initial = 10; break;
        case Field::VelocityPercent: initial = 50; break;
        case Field::VelocityHigh: initial = 127; break;
        case Field::Voices: initial = 4; break;
        case Field::Interval: initial = 7; break;
        case Field::Deviation: initial = 0; break;
        case Field::ChanceAmount:
        case Field::RandomAmount: initial = 20; break;
        case Field::RampStart:
        case Field::RampEnd:
        case Field::QuantizeAmount: initial = 100; break;
        case Field::FilterA:
            if (filter_ == NoteFilter::Count)
                initial = NoteFilters{}.every;
            break;
        case Field::FilterB:
            if (filter_ == NoteFilter::Velocity || filter_ == NoteFilter::Chance)
                initial = high;
            else if (filter_ == NoteFilter::Duration)
                initial = 4;
            break;
        default: break;
        }
        if (*value != initial) {
            *value = initial;
            numberChanged(field, false);
            repaint();
        }
        return true;
    }
    switch (field) {
    case Field::Gain: return setGain(0.);
    case Field::Pitch:
    case Field::Detune: return setPitch(field, 0, false);
    case Field::Start: return setField(field, 0);
    case Field::End: {
        const auto *tempo = root.reader().tempo();
        return commitForAll([&](const engine::ClipDetails &clip) {
            if (clip.kind != "audio")
                return setClipEnd(clip, clip.startMarkerTicks + clip.lengthTicks.value_or(0));
            const auto *item = nodeForEdit(clip);
            const auto origin = item ? item->posTicks : clip.posTicks.value_or(0);
            const auto toTicks = [&](double seconds) {
                return tempo ? tempo->secondsToTicks(tempo->ticksToSeconds(origin) + seconds) - origin
                             : static_cast<std::int64_t>(std::llround(seconds * (2. * textproj::kPPQ)));
            };
            auto target = std::max<std::int64_t>(1, endMarkerOf(clip));
            if (item && item->audio) {
                const auto &src = *item->audio;
                bool mapped = false;
                if (src.warpEnabled && src.warpMarkers && src.sourceLengthFrames > 0)
                    if (auto map = adi::audio::readWarpMap(*src.warpMarkers, static_cast<std::uint64_t>(src.sourceLengthFrames));
                        !map.markers.empty()) {
                        target = map.markers.back().tick;
                        mapped = true;
                    }
                if (!mapped && src.mediaInfo && src.mediaInfo->sampleRate.value_or(0) > 0) {
                    const auto nativeRate = static_cast<double>(*src.mediaInfo->sampleRate);
                    const auto rate = src.warpEnabled ? nativeRate : adi::audio::pitchedSampleRate(nativeRate, src.transposeSemis);
                    if (rate > 0.)
                        target = std::max<std::int64_t>(1, toTicks(static_cast<double>(src.sourceLengthFrames) / rate));
                }
                if (!src.warpEnabled) {
                    const auto current = item->sourceEndNs ? toTicks(static_cast<double>(*item->sourceEndNs) * 1e-9)
                                                           : endMarkerOf(clip);
                    TrackEdit edit;
                    if (target != current)
                        edit.ops.push_back(track_edits_detail::op("clip.setEndMarker",
                                                                  {{"id", clip.id}, {"ticks", target}}, "Set Clip End"));
                    return edit;
                }
            }
            return setClipEnd(clip, target);
        });
    }
    case Field::Position:
        return commitForAll([](const engine::ClipDetails &clip) {
            return setClipLoop(clip, clip.startMarkerTicks, loopLengthOf(clip));
        });
    case Field::Length:
        return commitForAll([](const engine::ClipDetails &clip) {
            return setClipLoop(clip, clip.loopStartTicks, std::max<std::int64_t>(1, endMarkerOf(clip) - clip.loopStartTicks));
        });
    case Field::Signature: {
        const auto inherit = [](const engine::ClipDetails &clip) {
            TrackEdit edit;
            if (clip.signature.local)
                edit.ops.push_back(track_edits_detail::op("clip.setTimeSignature", {{"id", clip.id}}, "Change Clip Time Signature"));
            return edit;
        };
        return commitForAll(inherit);
    }
    case Field::SourceTempo: {
        const auto *tempo = root.reader().tempo();
        const auto bpm = sample.sourceBpm();
        const auto initial = tempo ? tempo->bpmAt(details_->posTicks.value_or(0)) : 120.;
        return bpm <= 0. || std::abs(bpm - initial) < .01 || setWarp(true, initial);
    }
    default: return true; // Transpose and Stretch always return to their defaults after applying.
    }
}
void ClipViewPanel::mouseUp(const juce::MouseEvent &e) {
    if (edgeDrag_ || (thumbDrag_ && thumbLastY_ != e.y))
        mouseDrag(e);
    edgeDrag_ = false;
    thumbDrag_ = false;
}
std::vector<juce::Rectangle<int>> ClipViewPanel::textAreas() const {
    auto out = labels_;
    if (notes.isVisible())
        for (auto r : notes.textAreas())
            out.push_back(r + notes.getPosition());
    if (envelopesTab_.isVisible())
        out.push_back(envelopesTab_.getBounds().reduced(2, 0));
    if (grooveChooser_.isVisible()) out.push_back(grooveChooser_.getBounds().reduced(2, 0));
    if (sample.isVisible())
        out.push_back(juce::Rectangle<int>(0, 0, sample.getWidth(), SampleEditor::kRulerHeight) + sample.getPosition());
    return out;
}
void ClipViewPanel::paintOverChildren(juce::Graphics &g) {
    if (details_) {
        const auto *track = root.reader().findTrack(details_->trackId);
        if (track && (track->frozen || track->frozenByGroup != 0))
            g.fillAll(look::value.withAlpha(.2f));
    }
}
void ClipViewPanel::paint(juce::Graphics &g) {
    labels_.clear();
    g.fillAll(look::panel);
    auto text = [&](const juce::String &s, juce::Rectangle<int> r, juce::Justification j, juce::Colour c,
                    float height = 11.f, bool bold = false) {
        labels_.push_back(r);
        g.setColour(c);
        g.setFont(look::font(height, bold));
        g.drawText(s, r, j);
    };
    const auto title = titleArea(), header = headerArea();
    g.setColour(look::field);
    g.fillRect(header);
    g.setColour(look::band);
    if (panelsVertical())
        g.fillRect(0, kTitleHeight + kMainHeight + programHeight() - columnScroll(), kToolsWidth, 1);
    else if (!panelsFolded_)
        g.fillRect(kPanelWidth, 0, 1, getHeight());
    if (midi() || panelsFolded_)
        g.fillRect(panelWidth(), 0, 1, getHeight());
    if (!details_) {
        g.setColour(look::field);
        g.fillRect(title);
        g.setColour(look::lane);
        g.fillRect(editorArea());
        return;
    }
    const auto &d = *details_;
    const auto r = readings();
    const bool audioGroup = mixed_ || (audio() && !others_.empty());
    g.setColour(audioGroup ? look::field : d.muted ? look::mutedClip : colour_);
    g.fillRect(title);
    const auto dot = activatorArea().toFloat();
    const bool unlit = d.muted || r.activatorMixed;
    g.setColour(unlit ? look::buttonRest : look::accent);
    g.fillEllipse(dot);
    if (unlit) {
        g.setColour(look::buttonEdge);
        g.drawEllipse(dot.reduced(look::hairline / 2), look::hairline);
    }
    if (r.activatorMixed) {
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(activatorArea().withWidth(activatorArea().getWidth() / 2));
        g.setColour(look::accent);
        g.fillEllipse(dot);
    }
    // The Main panel (manual 8.2). Its fields read the clip; they act with the clip's own ops.
    if (!others_.empty()) {
        // Several clips shown: a striped title (manual 10.8).
        juce::Graphics::ScopedSaveState state(g);
        g.reduceClipRegion(title.withTrimmedLeft(20));
        g.setColour(look::textBright.withAlpha(0.22f));
        for (int x = title.getX() - title.getHeight(); x < title.getRight(); x += 8)
            g.drawLine(static_cast<float>(x), static_cast<float>(title.getBottom()), static_cast<float>(x + title.getHeight()),
                       static_cast<float>(title.getY()), 2.f);
    }
    if (!panelsFolded_)
        text(r.title, title.withTrimmedLeft(20).withTrimmedRight(4), juce::Justification::centredLeft,
             audioGroup ? look::text : look::ink, look::fontField, true);
    if (hasKeyboardFocus(false)) {
        g.setColour(look::focus);
        g.drawRect(title, 2);
    }
    // A scrolled column is cut at the title, which stays over it.
    const bool scrolled = columnScroll() > 0;
    if (scrolled) {
        g.saveState();
        g.reduceClipRegion(columnArea());
    }
    auto field = [&](Field which, const juce::String &name, const juce::String &value) {
        const auto box = fieldBox(which);
        if (box.isEmpty())
            return; // folded
        const auto set = setBox(which);
        const bool enabled = fieldEnabled(which);
        const int labelWidth = which == Field::Gain ? loopBox().getX() - box.getX() - 2
                                                   : box.getWidth() - (set.isEmpty() ? 0 : 26);
        text(name, {box.getX(), box.getY() - 15, labelWidth, 15},
             juce::Justification::centredLeft, enabled ? look::text : look::textDim, look::fontCaption);
        // Live's Set button: a small pill beside the field's name, the shared button at rest.
        if (!set.isEmpty()) {
            controls::button(g, set.toFloat(), enabled ? controls::ButtonState::Rest : controls::ButtonState::Disabled,
                             "Set", look::fontMicro);
            labels_.push_back(set);
        }
        controls::valueBox(g, box.toFloat(), enabled ? value : juce::String{}, std::nullopt, look::fontLabel);
        labels_.push_back(box);
    };
    field(Field::Start, "Start", r.start);
    field(Field::End, "End", r.end);
    if (const auto loop = loopBox(); !loop.isEmpty()) {
        // The shared button, lit while the clip loops. Looped and unlooped clips together: the
        // button is half lit (manual 10.8), its left half drawn lit over the button at rest.
        const bool enabled = loopAvailable();
        const auto state = !enabled ? controls::ButtonState::Disabled
                           : r.loop && !r.loopMixed ? controls::ButtonState::On : controls::ButtonState::Rest;
        controls::button(g, loop.toFloat(), state, "Loop", look::fontLabel);
        if (enabled && r.loopMixed) {
            juce::Graphics::ScopedSaveState half(g);
            g.reduceClipRegion(loop.withWidth(loop.getWidth() / 2));
            controls::button(g, loop.toFloat(), controls::ButtonState::On, "Loop", look::fontLabel);
        }
        labels_.push_back(loop);
    }
    field(Field::Position, "Position", r.position);
    field(Field::Length, "Length", r.length);
    field(Field::Signature, "Signature", r.signature);
    if (const auto gain = fieldBox(Field::Gain); !gain.isEmpty()) {
        const bool dragging = pressed_ == Field::Gain && dragged_;
        const double delta = dragging ? dragAmount_ : 0.;
        double lowDb = dragging ? draggedGain() : d.gainDb;
        double highDb = lowDb;
        for (const auto &layer : others_) {
            const double moved = dragging && sharedDragValue_ ? lowDb
                : std::clamp(layer.details.gainDb + delta, -kClipGainLimitDb, kClipGainLimitDb);
            lowDb = std::min(lowDb, moved);
            highDb = std::max(highDb, moved);
        }
        const bool mixed = highDb - lowDb >= 1e-6;
        field(Field::Gain, kGainLabel, mixed ? juce::String("*") : dragging ? draggedGainText_ : gainText_);
        const auto scale = gain.toFloat().reduced(3.f, 1.f);
        const auto centre = scale.getCentreX();
        const auto xOf = [&](double db) {
            return centre + scale.getWidth() * .5f * static_cast<float>(std::clamp(db / kClipGainLimitDb, -1., 1.));
        };
        const float barLeft = mixed ? xOf(lowDb) : std::min(centre, xOf(lowDb));
        const float barRight = mixed ? xOf(highDb) : std::max(centre, xOf(lowDb));
        g.setColour(look::accent);
        g.fillRect(barLeft, scale.getBottom() - 2.f, mixed ? std::max(1.f, barRight - barLeft) : barRight - barLeft, 2.f);
        g.setColour(look::textDim);
        g.fillRect(centre - .5f, scale.getBottom() - 2.f, 1.f, 2.f);
    }
    if (audio()) {
        const auto readPitch = [&](Field which, const char *unit) {
            const int delta = dragged_ && (pressed_ == Field::Pitch || pressed_ == Field::Detune)
                                  ? std::clamp(dragSteps_, -kPitchLimitCents, kPitchLimitCents) *
                                        (pressed_ == Field::Pitch ? 100 : 1)
                                  : 0;
            if (sharedDragValue_ && (pressed_ == Field::Pitch || pressed_ == Field::Detune))
                return juce::String(pitchPart(which, true)) + unit;
            const int primary = clipPitchPart(d, which, delta);
            const bool same = std::all_of(others_.begin(), others_.end(), [&](const ClipLayer &layer) {
                return clipPitchPart(layer.details, which, delta) == primary;
            });
            return same ? juce::String(primary) + unit : juce::String("*");
        };
        if (getHeight() < 180) {
            for (const auto which : {Field::Pitch, Field::Detune}) {
                const auto box = fieldBox(which);
                if (box.isEmpty())
                    continue;
                controls::valueBox(g, box.toFloat(), fieldEnabled(which) ? readPitch(which, which == Field::Pitch ? " st" : " ct")
                                                                        : juce::String{}, std::nullopt, look::fontLabel);
                labels_.push_back(box);
            }
        } else {
            field(Field::Pitch, "Pitch", readPitch(Field::Pitch, " st"));
            field(Field::Detune, "Detune", readPitch(Field::Detune, " ct"));
        }
    }
    if (const auto mode = scaleModeBox(); !mode.isEmpty()) {
        const auto scaleRoot = scaleRootBox(), scaleName = scaleNameBox();
        controls::button(g, mode.toFloat(), d.scale.local && !r.scaleModeMixed ? controls::ButtonState::On
                                                                            : controls::ButtonState::Rest,
                         "Scale", look::fontSmall);
        if (r.scaleModeMixed) {
            juce::Graphics::ScopedSaveState half(g);
            g.reduceClipRegion(mode.withWidth(mode.getWidth() / 2));
            controls::button(g, mode.toFloat(), controls::ButtonState::On, "Scale", look::fontSmall);
        }
        controls::chooser(g, scaleRoot.toFloat(), r.scaleRoot, look::fontSmall);
        controls::chooser(g, scaleName.toFloat(), r.scaleName, look::fontSmall);
        labels_.push_back(mode);
        labels_.push_back(scaleRoot);
        labels_.push_back(scaleName);
    }

    if (midi() && d.midiProgram && !panelsFolded_) {
        constexpr std::array names{"Bank", "Sub-Bank", "Program"};
        for (int index = 0; index < 3; ++index) {
            const auto box = programBox(index);
            const auto i = static_cast<std::size_t>(index);
            const int selected = programValue(index);
            text(names[i], box.translated(0, -kFieldLabel).withHeight(kFieldLabel),
                 juce::Justification::centredLeft, look::text, look::fontCaption);
            controls::chooser(g, box.toFloat(), selected >= 0 ? programText(selected) : juce::String("*"), look::fontSmall);
            labels_.push_back(box);
        }
    }

    if (const auto tools = toolsArea(); !tools.isEmpty()) {
        // The Pitch and Time panel (manual 8.5): its title, the range of the notes it acts on,
        // Transpose, and the utilities.
        // Its tabs: the shared tabs (language.png part D), one ground under the strip, and each tab
        // drawn in its own box so that the tabs stay where their clicks land.
        static constexpr const char *kTabNames[kToolTabs] = {"Pitch and Time", "Functions", "Chords", "Transform", "Generate"};
        controls::tabs(g, tabBox(0).getUnion(tabBox(kToolTabs - 1)).toFloat(), juce::StringArray(), -1, look::fontCaption);
        for (int tab = 0; tab < kToolTabs; ++tab) {
            const auto box = tabBox(tab);
            controls::tabs(g, box.toFloat(), juce::StringArray(juce::String(kTabNames[tab])), tab == toolsTab_ ? 0 : -1, look::fontCaption);
            labels_.push_back(box);
        }
        if (toolsTab_ == 1) {
            // ADI's Functions tab: the velocity functions with their amounts, and the note functions.
            const auto inner = tools.withTrimmedTop(2 * kTitleHeight).reduced(6, 5);
            text("Velocity", inner.withHeight(kFieldBox), juce::Justification::centredLeft, look::text, look::fontCaption, true);
            text("Notes", inner.withY(inner.getY() + 5 * kToolRow).withHeight(kFieldBox), juce::Justification::centredLeft, look::text, look::fontCaption, true);
            const auto number = [&](Field which, const juce::String &suffix) {
                const auto box = fieldBox(which);
                int low = 0, high = 0;
                const int shown = std::clamp(*plainField(which, &low, &high) + (dragged_ && pressed_ == which ? dragSteps_ : 0), low, high);
                controls::valueBox(g, box.toFloat(), juce::String(shown) + suffix, std::nullopt, look::fontLabel);
                labels_.push_back(box);
            };
            number(Field::VelocityAmount, "");
            number(Field::VelocityPercent, " %");
            number(Field::VelocityLow, "");
            number(Field::VelocityHigh, "");
            number(Field::Voices, "");
            // The Quantize settings: the value, which ends move, how far, and swing.
            const auto value = quantizeChooserBox();
            controls::chooser(g, value.toFloat(), kQuantizeValues[quantizeValue_].name, look::fontSmall);
            labels_.push_back(value);
            const auto starts = quantizeStartBox(), ends = quantizeEndBox();
            controls::button(g, starts.toFloat(), quantizeStarts ? controls::ButtonState::On : controls::ButtonState::Rest, "Start",
                             look::fontSmall);
            controls::button(g, ends.toFloat(), quantizeEnds ? controls::ButtonState::On : controls::ButtonState::Rest, "End",
                             look::fontSmall);
            labels_.push_back(starts);
            labels_.push_back(ends);
            const auto named = [&](Field which, const char *name) {
                const auto box = fieldBox(which);
                int low = 0, high = 0;
                const int shown = std::clamp(*plainField(which, &low, &high) + (dragged_ && pressed_ == which ? dragSteps_ : 0), low, high);
                // The shared value box's well; its name at the left and its value at the right, as before.
                controls::valueBox(g, box.toFloat(), {});
                text(name, box.reduced(3, 0), juce::Justification::centredLeft, look::text.withAlpha(0.7f), look::fontMicro);
                text(juce::String(shown) + "%", box.reduced(3, 0), juce::Justification::centredRight, look::text, look::fontCaption);
            };
            named(Field::QuantizeAmount, "Amt");
            named(Field::QuantizeSwing, "Swing");
        }
        if (toolsTab_ == 0) {
            const auto range = rangeBox();
            look::box(g, range.toFloat(), look::display);
            text(r.range, range.reduced(4, 0), juce::Justification::centred, look::display.contrasting(), look::fontLabel);
            const auto semitones = fieldBox(Field::Transpose);
            controls::valueBox(g, semitones.toFloat(), r.transpose, std::nullopt, look::fontLabel);
            labels_.push_back(semitones);
            // The Interval size: semitones, or the scale's degrees while Scale Mode is on.
            const auto interval = fieldBox(Field::Interval);
            const int size = std::clamp(intervalSize + (dragged_ && pressed_ == Field::Interval ? dragSteps_ : 0), -48, 48);
            controls::valueBox(g, interval.toFloat(), (size > 0 ? "+" : "") + juce::String(size) + (details_->scale.local ? " sd" : " st"),
                               std::nullopt, look::fontLabel);
            labels_.push_back(interval);
            // The Stretch control: 100 per cent until it is dragged or typed. The shared value box's
            // well; its name at the left and its value at the right, as before.
            const auto factor = fieldBox(Field::Stretch);
            controls::valueBox(g, factor.toFloat(), {});
            text("Stretch", factor.reduced(3, 0), juce::Justification::centredLeft, look::text.withAlpha(0.7f), look::fontMicro);
            text(juce::String(dragged_ && pressed_ == Field::Stretch ? std::clamp(100 + 5 * dragSteps_, 10, 1000) : 100) + "%", factor.reduced(3, 0),
                 juce::Justification::centredRight, look::text, look::fontLabel);
            // The Duration chooser, beside Set Length.
            const auto length = durationBox();
            controls::chooser(g, length.toFloat(), kDurations[duration_].name, look::fontSmall);
            labels_.push_back(length);
        }
        if (toolsTab_ == 2) {
            // ADI's Chords tab (ADR-0241 d2, from Cubase): the chord tools, and the overlap functions.
            const auto inner = tools.withTrimmedTop(2 * kTitleHeight).reduced(6, 5);
            text("Chords", inner.withHeight(kFieldBox), juce::Justification::centredLeft, look::text, look::fontCaption, true);
            text("Overlaps", inner.withY(inner.getY() + 4 * kToolRow).withHeight(kFieldBox), juce::Justification::centredLeft, look::text, look::fontCaption, true);
            // The chord type's chooser, beside Add Chord.
            const auto chord = chordBox();
            controls::chooser(g, chord.toFloat(), chordType().name, look::fontSmall);
            labels_.push_back(chord);
        }
        for (const auto tool : kTools) {
            const auto box = toolBox(tool);
            if (box.isEmpty())
                continue;
            controls::button(g, box.toFloat(), controls::ButtonState::Rest, toolName(tool), look::fontSmall);
            labels_.push_back(box);
        }
    }

    if (scrolled)
        g.restoreState();
    if (const auto thumb = scrollThumb(); !thumb.isEmpty()) {
        g.setColour(look::text.withAlpha(0.45f));
        g.fillRoundedRectangle(thumb.toFloat(), look::radiusSmall);
    }
    if (const auto strip = velocityStripArea(); !strip.isEmpty()) {
        // Live's Velocity Controls, under the lanes.
        g.setColour(look::field);
        g.fillRect(strip);
        g.setColour(look::band);
        g.fillRect(strip.withHeight(1));
        const auto selector = laneSelectorBox();
        const auto toggle = selector.translated(-17,0);
        controls::button(g,toggle.toFloat(),notes.laneHeight() ? controls::ButtonState::On : controls::ButtonState::Rest,"",look::fontSmall);
        g.setColour(look::text);
        for (int dy : {-2,2}) g.fillRect(toggle.getX()+3,toggle.getCentreY()+dy,9,1);
        juce::Path triangle;
        triangle.addTriangle(static_cast<float>(selector.getX()+2),static_cast<float>(selector.getY()+4),
                             static_cast<float>(selector.getRight()-2),static_cast<float>(selector.getY()+4),
                             static_cast<float>(selector.getCentreX()),static_cast<float>(selector.getBottom()-3));
        g.fillPath(triangle);
        const auto button = randomizeBox();
        controls::button(g, button.toFloat(), controls::ButtonState::Rest, "Randomize", look::fontSmall);
        labels_.push_back(button);
        const auto number = [&](Field which) {
            const auto box = fieldBox(which);
            int low = 0, high = 0;
            const int shown = std::clamp(*plainField(which, &low, &high) + (dragged_ && pressed_ == which ? dragSteps_ : 0), low, high);
            controls::valueBox(g, box.toFloat(), juce::String(shown), std::nullopt, look::fontCaption);
            labels_.push_back(box);
        };
        number(Field::RandomAmount);
        const auto start = fieldBox(Field::RampStart);
        text("Ramp", {start.getX() - 34, start.getY(), 30, start.getHeight()}, juce::Justification::centredRight, look::text, look::fontSmall);
        number(Field::RampStart);
        number(Field::RampEnd);
        if (const auto box = fieldBox(Field::Deviation); !box.isEmpty()) {
            int low = 127, high = -127;
            for (const auto& n : d.notes)
                if (notes.isSelected(n.id)) {
                    const auto value = dragged_ && pressed_ == Field::Deviation ?
                        std::clamp(deviation+dragSteps_,1-n.velocity,127-n.velocity) : notes.shown(n).variation.deviation;
                    low = std::min(low,value);
                    high = std::max(high,value);
                }
            if (low > high) low = high = 0;
            if (!dragged_) deviation = low;
            text("Deviation",{box.getX()-60,box.getY(),56,box.getHeight()},juce::Justification::centredRight,look::text,look::fontSmall);
            const auto signedText = [](int v){ return (v > 0 ? "+" : "") + juce::String(v); };
            controls::valueBox(g,box.toFloat(),low == high ? signedText(low) : signedText(low)+" / "+signedText(high),std::nullopt,look::fontTiny);
            labels_.push_back(box);
        }
        if (const auto chance = chanceControl(0); !chance.isEmpty()) {
            controls::button(g,chance.toFloat(),controls::ButtonState::Rest,"Randomize",look::fontSmall);
            labels_.push_back(chance);
            const auto amount = fieldBox(Field::ChanceAmount);
            const int value = std::clamp(chanceAmount + (dragged_ && pressed_ == Field::ChanceAmount ? dragSteps_ : 0),0,100);
            controls::valueBox(g,amount.toFloat(),juce::String(value)+"%",std::nullopt,look::fontCaption);
            labels_.push_back(amount);
            for (int item : {NoteEditor::kPlayAll,NoteEditor::kPlayOne,NoteEditor::kUngroupNotes})
                if (const auto box = chanceControl(item); !box.isEmpty()) {
                    const char* name = item == NoteEditor::kPlayAll ? "Play All" : item == NoteEditor::kPlayOne ? "Play One" : "Ungroup";
                    controls::button(g,box.toFloat(),controls::ButtonState::Rest,name,look::fontSmall);
                    labels_.push_back(box);
                }
        }
    }
    // The editor's header: its tab, and the editing grid at its right (manual 10.2.1).
    if (const auto fold = foldBox(); !envelopesShown() && !fold.isEmpty()) {
        // The header's switches: the shared button (language.png part B), lit while on.
        const auto onOff = [&](juce::Rectangle<int> box, bool on, const char *name) {
            controls::button(g, box.toFloat(), on ? controls::ButtonState::On : controls::ButtonState::Rest, name, look::fontSmall);
            labels_.push_back(box);
        };
        onOff(fold, notes.folded(), "Fold");
        onOff(drawBox(), notes.drawMode(), "Draw");
        onOff(trimBox(), notes.trimMode(), "Trim");
        if (const auto focus = focusBox(); !focus.isEmpty())
            onOff(focus, focus_, "Focus");
        if (const auto scale = scaleFoldBox(); !scale.isEmpty()) {
            onOff(scale, notes.scaleFolded(), "Scale");
            const auto *snapshot = root.reader().get();
            if (snapshot && snapshot->scaleMode) {
                const auto box = highlightBox();
                controls::button(g, box.toFloat(), controls::ButtonState::Rest, "", look::fontSmall);
                g.setColour(look::text);
                const juce::Rectangle<int> mark(box.getX() + 4, box.getCentreY() - 4, 9, 9);
                g.drawRect(mark);
                if (notes.highlightScale) {
                    const auto tick = getLookAndFeel().getTickShape(8.f);
                    g.fillPath(tick, tick.getTransformToScaleToFit(mark.reduced(1).toFloat(), true));
                }
                g.setFont(look::font(look::fontSmall));
                g.drawText("Highlight Scale", box.withTrimmedLeft(16), juce::Justification::centredLeft);
                labels_.push_back(box);
            } else {
                onOff(highlightBox(), notes.highlightScale, "Highlight");
            }
        }
        onOff(findBox(), filtersShown_, "Find");
        // What the notes are coloured by (ADI's addition): the shared chooser.
        const auto colours = coloursBox();
        controls::chooser(g, colours.toFloat(), NoteEditor::kNoteColourNames[static_cast<std::size_t>(notes.noteColours)], look::fontSmall);
        labels_.push_back(colours);
    }
    if (const auto bar = filterArea(); !bar.isEmpty()) {
        // Find and Select Notes: the chooser, the chosen filter's controls, Invert and Select.
        g.setColour(look::field);
        g.fillRect(bar);
        g.setColour(look::band);
        g.fillRect(bar.withY(bar.getBottom() - 1).withHeight(1));
        // The shared chooser, and its accent dot while the chosen filter is applied, moved left of
        // the chooser's arrow.
        const auto chooser = filterChooserBox();
        controls::chooser(g, chooser.toFloat(), kNoteFilterNames[static_cast<std::size_t>(filter_)], look::fontCaption);
        labels_.push_back(chooser);
        if (filters.applied[static_cast<std::size_t>(filter_)]) {
            g.setColour(look::accent);
            g.fillEllipse(static_cast<float>(chooser.getRight() - 19), static_cast<float>(chooser.getY() + 4), 5.f, 5.f);
        }
        for (int slot = 0; slot < filterFieldCount(); ++slot) {
            const auto which = slot == 0 ? Field::FilterA : slot == 1 ? Field::FilterB : Field::FilterC;
            const auto box = fieldBox(which);
            int low = 0, high = 0;
            const int shown = std::clamp(*plainField(which, &low, &high) + (dragged_ && pressed_ == which ? dragSteps_ : 0), low, high);
            text(filterFieldName(slot), {box.getX() - 46, box.getY(), 42, box.getHeight()}, juce::Justification::centredRight, look::text, look::fontSmall);
            controls::valueBox(g, box.toFloat(), juce::String(shown), std::nullopt, look::fontCaption);
            labels_.push_back(box);
        }
        // The filter's switches, Invert and Select: the shared button, lit while on.
        for (int i = 0; i < filterToggleCount(); ++i) {
            const auto box = filterToggleBox(i);
            controls::button(g, box.toFloat(), filterToggle(i) ? controls::ButtonState::On : controls::ButtonState::Rest, filterToggleName(i),
                             look::fontTiny);
            labels_.push_back(box);
        }
        const auto invert = filterInvertBox(), select = filterSelectBox();
        controls::button(g, invert.toFloat(),
                         filters.invert[static_cast<std::size_t>(filter_)] ? controls::ButtonState::On : controls::ButtonState::Rest, "Invert",
                         look::fontSmall);
        controls::button(g, select.toFloat(), controls::ButtonState::Rest, "Select", look::fontSmall);
        labels_.push_back(invert);
        labels_.push_back(select);
    }
    if (const auto warp = warpBox(); !warp.isEmpty()) {
        controls::button(g, warp.toFloat(),
                         node_->audio->warpEnabled && !r.warpMixed ? controls::ButtonState::On : controls::ButtonState::Rest,
                         "Warp", look::fontSmall);
        if (r.warpMixed) {
            juce::Graphics::ScopedSaveState half(g);
            g.reduceClipRegion(warp.withWidth(warp.getWidth() / 2));
            controls::button(g, warp.toFloat(), controls::ButtonState::On, "Warp", look::fontSmall);
        }
    }
    if (const auto box = fieldBox(Field::SourceTempo); !box.isEmpty()) {
        double bpm = sample.sourceBpm();
        if (pressed_ == Field::SourceTempo && dragged_) {
            const auto *tempo = root.reader().tempo();
            const auto fallback = tempo ? tempo->bpmAt(details_->posTicks.value_or(0)) : 120.;
            bpm = std::clamp((bpm > 0. ? bpm : fallback) + dragAmount_, .01, 999.99);
        }
        controls::valueBox(g, box.toFloat(), bpm > 0 ? juce::String(bpm, 2) + " BPM" : "Source BPM",
                           std::nullopt, look::fontSmall);
        labels_.push_back(box);
        for (const bool doubleTempo : {false, true}) {
            const auto factorBox = sourceTempoFactorBox(doubleTempo);
            if (factorBox.isEmpty())
                continue;
            const auto canApply = bpm > 0 && bpm * (doubleTempo ? 2. : .5) < 1000;
            controls::button(g, factorBox.toFloat(), canApply ? controls::ButtonState::Rest : controls::ButtonState::Disabled,
                             doubleTempo ? juce::String::fromUTF8("\xc3\x97" "2") : juce::String("/2"), look::fontSmall);
            labels_.push_back(factorBox);
        }
    }
    for (const bool loop : {false, true}) {
        const auto box = beatsBox(loop);
        if (box.isEmpty())
            continue;
        const auto &s = *details_->warpSettings;
        const auto division = std::find(std::begin(preserveValues), std::end(preserveValues), s.preserve);
        const auto index = division == std::end(preserveValues) ? 0 : static_cast<int>(division - std::begin(preserveValues));
        controls::chooser(g, box.toFloat(), loop ? loopNames[std::clamp(s.loopMode, 0, 2)] : preserveNames[index],
                          look::fontSmall, true);
        labels_.push_back(box);
    }
    for (const auto which : {Field::WarpValue, Field::WarpFlux}) {
        const auto box = fieldBox(which);
        if (box.isEmpty())
            continue;
        const auto control = *warpControl(which);
        const double delta = control.wholeSteps ? static_cast<double>(dragSteps_) : dragAmount_;
        const auto value = std::clamp(control.value + (pressed_ == which && dragged_ ? delta : 0.),
                                      control.low, control.high);
        const auto warpText = juce::String(control.label) + " " + juce::String(value, value == std::round(value) ? 0 : 1);
        controls::valueBox(g, box.toFloat(), warpText, std::nullopt, look::fontSmall);
        labels_.push_back(box);
    }
    if (const auto box = ramBox(); !box.isEmpty()) {
        const bool ram = *node_->audio->ramMode;
        controls::button(g, box.toFloat(), ram && !r.ramMixed ? controls::ButtonState::On : controls::ButtonState::Rest,
                         "RAM", look::fontSmall);
        if (r.ramMixed) {
            juce::Graphics::ScopedSaveState half(g);
            g.reduceClipRegion(box.withWidth(box.getWidth() / 2));
            controls::button(g, box.toFloat(), controls::ButtonState::On, "RAM", look::fontSmall);
        }
        labels_.push_back(box);
    }
    if (const auto box = warpModeBox(); !box.isEmpty()) {
        const auto selected = selectedWarpMode(*node_->audio, others_);
        const auto mode = selected.any ? selected.mode : audio::parseWarpMode(node_->audio->warpMode);
        const auto choice = std::find_if(kWarpModeChoices.begin(), kWarpModeChoices.end(),
                                         [mode](const auto &entry) { return entry.mode == mode; });
        const juce::String label = selected.mixed ? juce::String("*")
            : choice == kWarpModeChoices.end() ? kUnsetWarpModeLabel
            : kWarpModeLabels[static_cast<std::size_t>(choice - kWarpModeChoices.begin())];
        controls::chooser(g, box.toFloat(), label, look::fontSmall, selected.any);
        labels_.push_back(box);
    }
    const auto name = sampleNameBox();
    const auto metadata = sampleMetadataArea();
    if (audio() && (name.isEmpty() || metadata.contains(name)))
        text("Sample", header.withTrimmedLeft(8).withWidth(60),
             juce::Justification::centredLeft, look::text, look::fontBody, true);
    if (!name.isEmpty())
        text(r.sampleName, name, juce::Justification::centredLeft, look::textBright, look::fontLabel, true);
    if (const auto edit = sampleEditBox(); !edit.isEmpty()) {
        controls::button(g, edit.toFloat(), controls::ButtonState::Rest, "Edit", look::fontSmall);
        labels_.push_back(edit);
    }
    if (problem_.empty() && !r.sampleProperties.isEmpty() && !metadata.isEmpty()) {
        const auto propertiesArea = metadata.withTrimmedLeft(metadata.contains(name) ? name.getWidth() + 5 : 0);
        text(r.sampleProperties, propertiesArea, juce::Justification::centredLeft, look::text, look::fontLabel);
    }
    if (const auto grid = gridBox(); !grid.isEmpty()) {
        controls::chooser(g, grid.toFloat(), {});
        const auto value = grid.withTrimmedLeft(4).withTrimmedRight(14);
        labels_.push_back(value);
        g.setColour(look::text);
        g.setFont(look::font(look::fontSmall));
        g.drawFittedText(r.grid, value, juce::Justification::centredLeft, 1, .65f);
    } else if (!midi()) {
        text(r.grid, header.withTrimmedRight(8).removeFromRight(70), juce::Justification::centredRight, look::text, look::fontLabel);
    }
    if (!problem_.empty())
        text(juce::String(problem_), metadata, juce::Justification::centredLeft, look::text, look::fontLabel);
    if (!midi() && !audio()) {
        g.setColour(look::lane);
        g.fillRect(editorArea());
    }
}

// ---------------------------------------------------------------------------------------------
ClipViewResizer::ClipViewResizer(AdiRootComponent &r) : root(r) {
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    setTitle("Clip View height");
}
void ClipViewResizer::mouseDown(const juce::MouseEvent &e) {
    // With the detail views closed this edge only answers a double-click; the left button drags it.
    held = root.state().clipView && e.mods.isLeftButtonDown() && !e.mods.isPopupMenu();
    moved = closing = false;
    start = root.clipArea().getHeight();
    lastDelta = 0;
    stored = root.state().clipViewHeight;
}
void ClipViewResizer::mouseDrag(const juce::MouseEvent &e) {
    // A drag begins past the shared slop: a click's slip, or the first click of a double-click,
    // resizes nothing.
    moved = moved || (held && movedPastSlop(e));
    if (!moved)
        return;
    // Dragged to the very bottom of the window, past the Device View when it is open below, the view
    // closes when the mouse is let go; until then it stops at its floor.
    closing = e.getEventRelativeTo(&root).getPosition().y >= root.status.getY() - kCloseReach;
    lastDelta = e.getDistanceFromDragStartY();
    root.resizeClipView(start - lastDelta);
}
void ClipViewResizer::mouseUp(const juce::MouseEvent &e) {
    if (e.getDistanceFromDragStartY() != lastDelta && (e.mouseWasDraggedSinceMouseDown() || movedPastSlop(e)))
        mouseDrag(e);
    held = false;
    const bool closeNow = std::exchange(closing, false);
    if (!std::exchange(moved, false))
        return; // a click: nothing changed, nothing to keep
    if (closeNow && root.state().clipView) {
        // Opened again, it has the height it had before the drag, not its floor. Refused (the window's
        // state could not be kept), it stays open at that height.
        root.state().clipViewHeight = stored;
        if (!root.setDetailViews(false, root.state().docked))
            root.resizeClipView(stored);
    } else {
        root.persist();
    }
}
void ClipViewResizer::mouseDoubleClick(const juce::MouseEvent &e) {
    held = closing = moved = false;
    if (!e.mods.isPopupMenu())
        root.toggleDetailRow();
}
} // namespace adi::ui
