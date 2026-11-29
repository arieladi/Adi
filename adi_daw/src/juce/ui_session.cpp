// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_session.hpp"

#include "ui_look.hpp"

#include <algorithm>
#include <cmath>

namespace adi::ui {
namespace sv = session_view;

namespace {
juce::Rectangle<float> rect(const sv::Box &b) {
    return {static_cast<float>(b.x), static_cast<float>(b.y), static_cast<float>(b.w), static_cast<float>(b.h)};
}
juce::Rectangle<int> rectInt(const sv::Box &b) { return {b.x, b.y, b.w, b.h}; }

// The sheet's corner radii: a slot, a title and a row 3, the switch's group 8 and its lit half 4.
constexpr float kSlotRadius = 3.f, kGroupRadius = 8.f, kHalfRadius = 4.f;

// Colours, all from the theme's roles (no new look: ADR-0243). The sheet's greys map onto the roles
// that carry the same values in Dark (theme.cpp); the return title's grey is between text and dim.
juce::Colour ground() { return look::browserEdge; }      // the view's ground (#202020)
juce::Colour emptySlot() { return look::panel; }         // an empty slot (#2a2a2b)
juce::Colour emptyStop() { return look::outline; }       // its Stop square (#4a4a4c)
juce::Colour statusGround() { return look::band; }       // the Track Status row (#262626)
juce::Colour statusStopColour() { return look::textDim; } // its Clip Stop (#8c8c8c)
juce::Colour returnTitle() { return look::text.interpolatedWith(look::textDim, 0.5f); } // #b7b7c2
juce::Colour selectionLine() { return look::textBright; } // the selection's outline (#ffffff)

// The launch triangle in a launch block, as the sheet draws it: (x+6, y+5), (x+13, mid), (x+6, y+h-5).
juce::Path launchTriangle(const sv::Box &block) {
    juce::Path p;
    const auto x = static_cast<float>(block.x), y = static_cast<float>(block.y), h = static_cast<float>(block.h);
    p.addTriangle(x + 6.f, y + 5.f, x + 13.f, y + h / 2.f, x + 6.f, y + h - 5.f);
    return p;
}
void drawTriangle(juce::Graphics &g, const sv::Box &block, juce::Colour c, bool outlined) {
    g.setColour(c);
    const auto p = launchTriangle(block);
    if (outlined)
        g.strokePath(p, juce::PathStrokeType(1.5f));
    else
        g.fillPath(p);
}
// The launch block: the ink over the slot's colour, darker while the slot plays or waits.
void drawBlock(juce::Graphics &g, const sv::Box &block, float opacity) {
    g.setColour(look::ink.withAlpha(opacity));
    g.fillRoundedRectangle(rect(block), kSlotRadius);
}
void text(juce::Graphics &g, const juce::String &t, juce::Rectangle<int> r, float size, bool bold, juce::Colour c,
          juce::Justification j = juce::Justification::centredLeft) {
    g.setColour(c);
    g.setFont(look::font(size, bold));
    g.drawText(t, r, j, true);
}
} // namespace

SessionViewPanel::SessionViewPanel() {
    setWantsKeyboardFocus(true);
    setOpaque(true);
}

void SessionViewPanel::setMixerHeight(int h) {
    if (h != mixerHeight_) {
        mixerHeight_ = h;
        place();
    }
}
void SessionViewPanel::setLaunchQuantization(const juce::String &t) {
    if (t != launchQuantization_) {
        launchQuantization_ = t;
        repaint(rectInt(layout_.strip()));
    }
}
void SessionViewPanel::setFollowActionsOn(bool on) {
    if (on != followActions_) {
        followActions_ = on;
        repaint(rectInt(layout_.strip()));
    }
}
void SessionViewPanel::setBlinkOn(bool on) {
    if (on != blinkOn_) {
        blinkOn_ = on;
        repaint();
    }
}
void SessionViewPanel::scrollTo(int x, std::size_t row) {
    scrollX_ = x;
    firstRow_ = row;
    place();
}
void SessionViewPanel::resized() { place(); }
void SessionViewPanel::place() {
    layout_.place(model, getWidth(), getHeight(), mixerHeight_, scrollX_, firstRow_);
    scrollX_ = layout_.scrollX();
    firstRow_ = layout_.firstRow();
    project_ = model.projectRevision();
    repaint();
    if (onPlaced)
        onPlaced();
}
void SessionViewPanel::refresh() {
    if (model.projectRevision() != project_) {
        place();
        live_ = model.liveRevision();
        selection_ = model.selectionRevision();
        return;
    }
    if (model.liveRevision() != live_ || model.selectionRevision() != selection_) {
        live_ = model.liveRevision();
        selection_ = model.selectionRevision();
        repaint();
    }
}

juce::Colour SessionViewPanel::trackColour(std::size_t c) const {
    const auto &col = model.column(c);
    return col.color ? look::paletteColour(*col.color) : look::trackColour(c);
}
juce::Colour SessionViewPanel::clipColour(std::size_t c, std::size_t r) const {
    const auto &s = model.slot(c, r);
    return s.color ? look::paletteColour(*s.color) : trackColour(c);
}

void SessionViewPanel::paint(juce::Graphics &g) {
    g.fillAll(look::frame);
    g.setColour(ground());
    g.fillRoundedRectangle(getLocalBounds().toFloat(), 6.f);
    paintStrip(g);

    // The group bars over the titles.
    for (const auto &bar : layout_.groupBars()) {
        if (!layout_.columnVisible(bar.column))
            continue;
        g.saveState();
        g.reduceClipRegion(rectInt(layout_.trackArea()));
        g.setColour(trackColour(bar.column));
        g.fillRoundedRectangle(rect(bar.box), static_cast<float>(bar.box.h) / 2.f);
        g.restoreState();
    }
    // The tracks, clipped to their area left of the returns; the returns over them.
    {
        g.saveState();
        g.reduceClipRegion(rectInt(layout_.trackArea()));
        for (std::size_t c = 0; c < model.columnCount(); ++c)
            if (model.column(c).kind != sv::ColumnKind::Return && layout_.columnVisible(c))
                paintColumn(g, c);
        g.restoreState();
    }
    for (std::size_t c = 0; c < model.columnCount(); ++c)
        if (model.column(c).kind == sv::ColumnKind::Return)
            paintColumn(g, c);
    // Live's words in the empty ground between the tracks and the returns.
    const auto drop = layout_.dropArea();
    if (drop.w > 80) {
        const auto slots = layout_.slotArea();
        const int mid = slots.y + slots.h / 2;
        text(g, "Drop Files and", {drop.x, mid - 14, drop.w, 16}, 12.f, false, look::textFaint, juce::Justification::centred);
        text(g, "Devices Here", {drop.x, mid + 3, drop.w, 16}, 12.f, false, look::textFaint, juce::Justification::centred);
    }
    paintMain(g);
    // The rules between the slot area and the mixer part's three parts are the mixer's own.
    if (layout_.mixerHeight() > 0) {
        g.setColour(look::separator);
        g.drawHorizontalLine(layout_.mixerTop() - 5, 4.f, static_cast<float>(getWidth() - 4));
    }
}

void SessionViewPanel::paintStrip(juce::Graphics &g) const {
    const auto strip = layout_.strip();
    const int baseY = strip.y;
    text(g, "Launch", {12, baseY, 44, strip.h}, 10.5f, false, look::textDim);
    const auto chooser = layout_.launchChooser();
    g.setColour(look::chooser);
    g.fillRoundedRectangle(rect(chooser), kHalfRadius);
    g.setColour(look::outline);
    g.drawRoundedRectangle(rect(chooser).reduced(0.5f), kHalfRadius, 1.f);
    text(g, launchQuantization_, rectInt(chooser).withTrimmedLeft(6).withTrimmedRight(14), 9.5f, false, look::text);
    {
        juce::Path v;
        const auto cx = static_cast<float>(chooser.right() - 12), cy = static_cast<float>(chooser.y) + static_cast<float>(chooser.h) / 2.f - 2.f;
        v.startNewSubPath(cx, cy);
        v.lineTo(cx + 3.5f, cy + 3.5f);
        v.lineTo(cx + 7.f, cy);
        g.setColour(look::textDim);
        g.strokePath(v, juce::PathStrokeType(1.5f));
    }
    text(g, "Follow actions", {134, baseY, 80, strip.h}, 10.5f, false, look::textDim);
    const auto follow = layout_.followSwitch();
    g.setColour(followActions_ ? look::accent : look::chooser);
    g.fillRoundedRectangle(rect(follow), static_cast<float>(follow.h) / 2.f);
    {
        const float r = 4.5f;
        const float knobX = followActions_ ? static_cast<float>(follow.right()) - 7.f : static_cast<float>(follow.x) + 7.f;
        g.setColour(followActions_ ? look::ink : look::textDim);
        g.fillEllipse(knobX - r, static_cast<float>(follow.y) + static_cast<float>(follow.h) / 2.f - r, 2 * r, 2 * r);
    }

    // The two-button switch (ADR-0269 d2): Session lit while it is shown.
    paintViewSwitch(g, layout_.viewSwitch(), layout_.switchHalf(sv::MainView::Session),
                    layout_.switchHalf(sv::MainView::Arrangement), sv::MainView::Session);
}

void paintViewSwitch(juce::Graphics &g, const sv::Box &sw, const sv::Box &session, const sv::Box &arrangement,
                     sv::MainView lit) {
    // The lit half in the accent with its icon in ink; the other's icon dim. Session's icon is three
    // columns, the Arrangement's three lanes (the sheet).
    g.setColour(look::group);
    g.fillRoundedRectangle(rect(sw), kGroupRadius);
    g.setColour(look::groupEdge);
    g.drawRoundedRectangle(rect(sw).reduced(0.5f), kGroupRadius, 1.f);
    const bool sessionLit = lit == sv::MainView::Session;
    g.setColour(look::accent);
    g.fillRoundedRectangle(rect(sessionLit ? session : arrangement), kHalfRadius);
    g.setColour(sessionLit ? look::ink : look::textDim);
    for (int k = 0; k < 3; ++k)
        g.fillRoundedRectangle(static_cast<float>(session.x + 7 + k * 5), static_cast<float>(session.y + 4), 3.f, 8.f, 1.f);
    g.setColour(sessionLit ? look::textDim : look::ink);
    for (int k = 0; k < 3; ++k)
        g.fillRoundedRectangle(static_cast<float>(arrangement.x + 6), static_cast<float>(arrangement.y) + 4.f + 3.2f * static_cast<float>(k),
                               14.f, 2.f, 1.f);
}

ViewSwitch::ViewSwitch() {
    setTitle("Session/Arrangement");
    setTooltip("Switch between the Session View and the Arrangement View (Tab).");
    setSize(kWidth, kHeight);
}
sv::Box ViewSwitch::half(sv::MainView v) const noexcept {
    // The halves as the Session View's strip places them (Layout::switchHalf), in the switch's own box.
    const auto &m = sv::sheetMeasures();
    const int inset = (kWidth - 2 * m.switchHalf) / 2;
    return {v == sv::MainView::Session ? inset : kWidth - inset - m.switchHalf, 2, m.switchHalf, kHeight - 4};
}
std::optional<sv::MainView> ViewSwitch::halfAt(juce::Point<int> p) const noexcept {
    for (const auto v : {sv::MainView::Session, sv::MainView::Arrangement})
        if (half(v).contains(p.x, p.y))
            return v;
    return std::nullopt;
}
void ViewSwitch::paint(juce::Graphics &g) {
    paintViewSwitch(g, {0, 0, kWidth, kHeight}, half(sv::MainView::Session), half(sv::MainView::Arrangement),
                    sv::MainView::Arrangement);
}
void ViewSwitch::mouseDown(const juce::MouseEvent &e) {
    if (!e.mods.isLeftButtonDown())
        return;
    if (const auto v = halfAt(e.getPosition()); v && onView)
        onView(*v);
}

void SessionViewPanel::paintColumn(juce::Graphics &g, std::size_t c) const {
    const auto &col = model.column(c);
    const auto title = layout_.title(c);
    const bool ret = col.kind == sv::ColumnKind::Return;
    g.setColour(ret ? returnTitle() : trackColour(c));
    g.fillRoundedRectangle(rect(title), kSlotRadius);
    if (model.trackSelected(c)) {
        g.setColour(selectionLine());
        g.drawRoundedRectangle(rect(title).reduced(0.7f), kSlotRadius, 1.4f);
    }
    int nameX = title.x + 8;
    if (col.kind == sv::ColumnKind::Group) {
        // The fold: a ring with its chevron, as the sheet's group titles.
        const auto cx = static_cast<float>(title.x + 11), cy = static_cast<float>(title.y + 12);
        g.setColour(look::ink);
        g.drawEllipse(cx - 5.5f, cy - 5.5f, 11.f, 11.f, 1.5f);
        juce::Path v;
        v.startNewSubPath(cx - 2.5f, cy - 1.f);
        v.lineTo(cx, cy + 1.5f);
        v.lineTo(cx + 2.5f, cy - 1.f);
        g.strokePath(v, juce::PathStrokeType(1.5f));
        nameX = title.x + 22;
    }
    text(g, juce::String::fromUTF8(col.name.c_str()), {nameX, title.y, title.right() - nameX - 4, title.h}, 11.5f, true,
         look::ink);

    if (ret) {
        g.setColour(look::band);
        g.fillRoundedRectangle(rect(layout_.returnBody(c)), kSlotRadius);
    } else {
        const auto first = layout_.firstRow();
        for (std::size_t r = first; r < first + layout_.rowsShown(); ++r)
            paintSlot(g, c, r);
    }
    paintStatus(g, c);
}

void SessionViewPanel::paintSlot(juce::Graphics &g, std::size_t c, std::size_t r) const {
    const auto box = layout_.slot(c, r);
    const auto block = layout_.launchBlock(c, r);
    const auto &facts = model.slot(c, r);
    const auto state = model.slotState(c, r);
    const auto &col = model.column(c);
    const bool group = col.kind == sv::ColumnKind::Group;
    const bool selected = model.slotSelected(c, r);

    if (state == sv::SlotState::Recording || state == sv::SlotState::QueuedRecord) {
        // Recording: the slot red with a lighter block (the sheet's Lead Vocals slot); queued to record,
        // the empty slot's record circle blinks (manual 19).
        if (state == sv::SlotState::Recording) {
            g.setColour(look::record.withAlpha(0.85f));
            g.fillRoundedRectangle(rect(box), kSlotRadius);
            drawBlock(g, block, 0.5f);
            drawTriangle(g, block, look::record, false);
            text(g, juce::String::fromUTF8(facts.name.c_str()), rectInt(box).withTrimmedLeft(24).withTrimmedRight(3), 10.f,
                 true, look::ink);
        } else {
            g.setColour(emptySlot());
            g.fillRoundedRectangle(rect(box), kSlotRadius);
            const auto stop = layout_.slotStop(c, r);
            g.setColour(look::record.withAlpha(blinkOn_ ? 0.75f : 0.3f));
            g.fillEllipse(static_cast<float>(stop.x) - 0.3f, static_cast<float>(stop.y) - 0.3f, 7.6f, 7.6f);
        }
    } else if (state == sv::SlotState::Empty && !(group && facts.groupOccupied)) {
        g.setColour(emptySlot());
        g.fillRoundedRectangle(rect(box), kSlotRadius);
        const auto stop = layout_.slotStop(c, r);
        if (col.kind == sv::ColumnKind::Clips && col.armed) {
            // An armed track's empty slot: the record circle (manual 19.1).
            g.setColour(look::record.withAlpha(0.75f));
            g.fillEllipse(static_cast<float>(stop.x) - 0.3f, static_cast<float>(stop.y) - 0.3f, 7.6f, 7.6f);
        } else if (facts.hasStop) {
            g.setColour(emptyStop());
            g.fillRoundedRectangle(rect(stop), 1.2f);
        }
    } else {
        const auto colour = facts.deactivated ? look::mutedClip : clipColour(c, r);
        const bool playing = state == sv::SlotState::Playing || state == sv::SlotState::QueuedStop;
        const bool queued = state == sv::SlotState::QueuedStart;
        if (group) {
            // A group slot: shaded in the held clip's colour with the sheet's stripes (manual 7.1).
            g.setColour(colour.withAlpha(0.42f));
            g.fillRoundedRectangle(rect(box), kSlotRadius);
            g.setColour(colour.withAlpha(0.55f));
            for (int q = 0; q < 5; ++q)
                g.drawLine(static_cast<float>(box.x + 26 + q * 15), static_cast<float>(box.bottom() - 3),
                           static_cast<float>(box.x + 34 + q * 15), static_cast<float>(box.y + 3), 2.f);
            drawBlock(g, block, playing || queued ? 0.6f : 0.3f);
        } else {
            g.setColour(colour);
            g.fillRoundedRectangle(rect(box), kSlotRadius);
            drawBlock(g, block, playing || queued ? 0.6f : 0.25f);
            text(g, juce::String::fromUTF8(facts.name.c_str()), rectInt(box).withTrimmedLeft(24).withTrimmedRight(3), 10.f,
                 true, look::ink);
        }
        // The triangle: green while it plays; while it waits to start, the sheet's outlined green one,
        // blinking; while it waits to stop, the green one blinking (manual 7.4).
        if (queued)
            drawTriangle(g, block, blinkOn_ ? look::play : look::ink, blinkOn_);
        else if (state == sv::SlotState::QueuedStop)
            drawTriangle(g, block, blinkOn_ ? look::play : look::ink, false);
        else
            drawTriangle(g, block, playing ? look::play : look::ink, false);
        // Follow Actions on: Live marks the launch button (manual 16). The sheet draws no mark, so
        // none is drawn until its look is agreed (session window log, "For the director").
    }
    if (selected) {
        g.setColour(selectionLine());
        g.drawRoundedRectangle(rect(box).expanded(0.5f).reduced(0.75f), kSlotRadius, 1.5f);
    }
}

void SessionViewPanel::paintStatus(juce::Graphics &g, std::size_t c) const {
    const auto box = layout_.status(c);
    g.setColour(statusGround());
    g.fillRoundedRectangle(rect(box), kSlotRadius);
    if (model.column(c).kind == sv::ColumnKind::Return)
        return;
    const auto &live = model.trackLive(c);
    const auto stop = layout_.statusStop(c);
    const bool blinkStop = live.stopQueued && blinkOn_;
    g.setColour(blinkStop ? look::play : statusStopColour());
    g.fillRoundedRectangle(rect(stop), 1.5f);
    if (live.source == engine::LaunchTrackSource::Session && live.playingClip != 0) {
        // A looping clip's pie with its loop count and length (manual 7.3).
        const float cx = static_cast<float>(box.x + 13), cy = static_cast<float>(box.y + 10);
        g.setColour(look::display);
        g.fillEllipse(cx - 6.f, cy - 6.f, 12.f, 12.f);
        // The pie fills clockwise from the top as the loop plays; a clip that does not loop keeps the
        // sheet's drawing (250 degrees) until Live's one-shot reading is in.
        const auto fraction = live.loopFraction();
        const float sweep = juce::MathConstants<float>::twoPi * (fraction ? static_cast<float>(*fraction) : 250.f / 360.f);
        if (sweep > 0.f) {
            juce::Path arc;
            arc.addCentredArc(cx, cy, 3.f, 3.f, 0.f, 0.f, sweep, true);
            g.setColour(look::play);
            g.strokePath(arc, juce::PathStrokeType(6.f));
        }
        text(g, juce::String(static_cast<juce::int64>(live.completedLoops)), {box.x + 22, box.y, 14, box.h}, 10.f, true,
             look::play, juce::Justification::centred);
    }
}

void SessionViewPanel::paintMain(juce::Graphics &g) const {
    const auto title = layout_.mainTitle();
    g.setColour(look::textBright);
    g.fillRoundedRectangle(rect(title), kSlotRadius);
    text(g, "Main", rectInt(title).withTrimmedLeft(8), 11.5f, true, look::ink);
    const auto first = layout_.firstRow();
    for (std::size_t r = first; r < first + layout_.rowsShown(); ++r) {
        const auto row = layout_.scene(r);
        const auto block = layout_.sceneLaunch(r);
        const auto &scene = model.scene(r);
        const auto &live = model.sceneLive(r);
        const bool on = live.playing > 0;
        g.setColour(on ? look::laneSelected : look::panel);
        g.fillRoundedRectangle(rect(row), kSlotRadius);
        g.setColour(look::display.withAlpha(0.7f));
        g.fillRoundedRectangle(rect(block), kSlotRadius);
        if (live.triggered)
            drawTriangle(g, block, blinkOn_ ? look::play : look::textDim, blinkOn_);
        else
            drawTriangle(g, block, on ? look::play : look::textDim, false);
        const bool named = !scene.name.empty();
        text(g, named ? juce::String::fromUTF8(scene.name.c_str()) : juce::String(scene.number),
             rectInt(row).withTrimmedLeft(24).withTrimmedRight(50), 10.5f, on,
             named ? (on ? look::text : look::text.darker(0.1f)) : look::textFaint);
        if (scene.tempoEnabled || scene.signatureEnabled) {
            juce::String what;
            if (scene.tempoEnabled)
                what << juce::String(scene.tempoBpm, 2);
            if (scene.signatureEnabled)
                what << (what.isEmpty() ? "" : " ") << juce::String(scene.signatureNumerator) << "/"
                     << juce::String(scene.signatureDenominator);
            text(g, what, rectInt(row).withTrimmedRight(8), 9.5f, false, look::value, juce::Justification::centredRight);
        }
        if (model.sceneSelected(r)) {
            g.setColour(selectionLine());
            g.drawRoundedRectangle(rect(row).reduced(0.75f), kSlotRadius, 1.5f);
        }
    }
    const auto status = layout_.mainStatus();
    g.setColour(statusGround());
    g.fillRoundedRectangle(rect(status), kSlotRadius);
    g.setColour(statusStopColour());
    g.fillRoundedRectangle(rect(layout_.stopAll()), 1.5f);
    text(g, "Stop Clips", rectInt(status).withTrimmedLeft(24), 10.f, false, look::textDim);
    // Back to Arrangement: lit while what plays differs from the Arrangement (manual 7.5).
    const auto back = layout_.backToArrangement();
    const float cx = static_cast<float>(back.x) + static_cast<float>(back.w) / 2.f + 2.f, cy = static_cast<float>(back.y) + static_cast<float>(back.h) / 2.f;
    juce::Path arrow;
    arrow.startNewSubPath(cx + 4.f, cy - 4.f);
    arrow.lineTo(cx - 4.f, cy);
    arrow.lineTo(cx + 4.f, cy + 4.f);
    g.setColour(model.backToArrangementLit() ? look::accent : look::textFaint);
    g.strokePath(arrow, juce::PathStrokeType(1.7f));
}

// ---- input ----------------------------------------------------------------------------------------

void SessionViewPanel::apply(const sv::Outcome &out) {
    // The selection is the window's: applied here when no edit comes with it (an edit's selection
    // names what the edit makes, applied by the owner after the rebuild).
    if (out.selection && out.edits.empty() && out.copies.empty()) {
        model.select(*out.selection);
        keepInView();
        refresh();
    }
    if (!out.refusal.empty() && onMessage)
        onMessage(out.refusal);
    if (onOutcome)
        onOutcome(out);
}

void SessionViewPanel::keepInView() {
    const auto &s = model.selection();
    int x = scrollX_;
    auto row = firstRow_;
    if (s.focus == sv::Focus::Slot || s.focus == sv::Focus::Track)
        if (const auto c = model.columnOf(s.track))
            x = layout_.scrollXToShow(*c);
    if (s.focus == sv::Focus::Slot || s.focus == sv::Focus::Scene)
        if (const auto r = model.rowOf(s.scene))
            row = layout_.firstRowToShow(*r);
    if (x != scrollX_ || row != firstRow_)
        scrollTo(x, row);
}

void SessionViewPanel::press(juce::Point<int> p, const juce::ModifierKeys &mods) {
    const auto hit = layout_.hit(p.x, p.y);
    const bool command = mods.isCommandDown(), shift = mods.isShiftDown();
    auto ctx = context;
    ctx.view = sv::MainView::Session;
    switch (hit.part) {
    case sv::Part::SwitchSession: {
        sv::Outcome out;
        out.view = sv::MainView::Session;
        apply(out);
        return;
    }
    case sv::Part::SwitchArrangement: {
        sv::Outcome out;
        out.view = sv::MainView::Arrangement;
        apply(out);
        return;
    }
    case sv::Part::LaunchQuantization:
        if (onLaunchQuantization)
            onLaunchQuantization();
        return;
    case sv::Part::FollowActions:
        if (onFollowActions)
            onFollowActions();
        return;
    case sv::Part::SlotLaunch:
        heldLaunch_ = std::pair{hit.column, hit.row};
        apply(sv::launchSlot(model, hit.column, hit.row, ctx));
        return;
    case sv::Part::Slot:
        apply(sv::click(model, {sv::Target::Slot, hit.column, hit.row, command, shift}));
        return;
    case sv::Part::Title:
        apply(sv::click(model, {sv::Target::Track, hit.column, 0, command, shift}));
        return;
    case sv::Part::StatusStop: apply(sv::stopColumn(model, hit.column, ctx)); return;
    case sv::Part::SceneLaunch: apply(sv::launchScene(model, hit.row, ctx)); return;
    case sv::Part::Scene: apply(sv::click(model, {sv::Target::Scene, 0, hit.row, command, shift})); return;
    case sv::Part::StopAll: apply(sv::run(sv::Command::StopAll, model, ctx)); return;
    case sv::Part::BackToArrangement: apply(sv::run(sv::Command::BackToArrangement, model, ctx)); return;
    case sv::Part::None:
    case sv::Part::Status:
    case sv::Part::MainTitle:
    case sv::Part::MainStatus:
    case sv::Part::DropArea:
    case sv::Part::Grid: return;
    }
}

void SessionViewPanel::release(juce::Point<int>) {
    if (!heldLaunch_)
        return;
    const auto [c, r] = *heldLaunch_;
    heldLaunch_.reset();
    auto ctx = context;
    ctx.view = sv::MainView::Session;
    auto out = sv::releaseSlot(model, c, r, ctx);
    if (!out.launches.empty() || !out.refusal.empty())
        apply(out);
}

void SessionViewPanel::mouseDown(const juce::MouseEvent &e) {
    if (!e.mods.isLeftButtonDown())
        return;
    focusIfShowing(*this);
    press(e.getPosition(), e.mods);
}
void SessionViewPanel::mouseUp(const juce::MouseEvent &e) { release(e.getPosition()); }
void SessionViewPanel::mouseDoubleClick(const juce::MouseEvent &e) {
    if (!e.mods.isPopupMenu())
        doubleClick(e.getPosition());
}

void SessionViewPanel::doubleClick(juce::Point<int> p) {
    // Live: a double-click on an empty slot of a MIDI track makes an empty MIDI clip there (Insert MIDI
    // Clip, selected for the Clip View). Elsewhere nothing yet: a clip's double-click opens the Clip
    // View, not wired (the session window log, Unfinished).
    const auto hit = layout_.hit(p.x, p.y);
    if (hit.part != sv::Part::Slot || hit.column >= model.columnCount() || hit.row >= model.sceneCount())
        return;
    const auto &facts = model.column(hit.column);
    if (facts.kind != sv::ColumnKind::Clips || !facts.midi || model.slot(hit.column, hit.row).clip != 0)
        return;
    apply(sv::click(model, {sv::Target::Slot, hit.column, hit.row, false, false}));
    auto ctx = context;
    ctx.view = sv::MainView::Session;
    apply(sv::run(sv::Command::InsertMidiClip, model, ctx));
}
void SessionViewPanel::mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &w) {
    // Up and down by scenes; sideways (or with Shift) by pixels, as the Arrangement's wheel.
    const bool sideways = e.mods.isShiftDown() || std::abs(w.deltaX) > std::abs(w.deltaY);
    if (sideways) {
        const float d = std::abs(w.deltaX) > std::abs(w.deltaY) ? w.deltaX : w.deltaY;
        scrollTo(scrollX_ - static_cast<int>(std::lround(d * 200.f)), firstRow_);
        return;
    }
    const int rows = w.deltaY < 0 ? 1 : (w.deltaY > 0 ? -1 : 0);
    const auto row = rows < 0 ? (firstRow_ > 0 ? firstRow_ - 1 : 0) : firstRow_ + static_cast<std::size_t>(rows);
    scrollTo(scrollX_, row);
}

std::optional<sv::KeyChord> SessionViewPanel::chordOf(const juce::KeyPress &key) {
    sv::KeyChord k;
    const auto mods = key.getModifiers();
    k.command = mods.isCommandDown();
    k.shift = mods.isShiftDown();
    k.alt = mods.isAltDown();
    const int code = key.getKeyCode();
    if (code == juce::KeyPress::tabKey)
        k.key = sv::Key::Tab;
    else if (code == juce::KeyPress::F3Key)
        k.key = sv::Key::F3;
    else if (code == juce::KeyPress::returnKey)
        k.key = sv::Key::Enter;
    else if (code == juce::KeyPress::escapeKey)
        k.key = sv::Key::Escape;
    else if (code == juce::KeyPress::upKey)
        k.key = sv::Key::Up;
    else if (code == juce::KeyPress::downKey)
        k.key = sv::Key::Down;
    else if (code == juce::KeyPress::leftKey)
        k.key = sv::Key::Left;
    else if (code == juce::KeyPress::rightKey)
        k.key = sv::Key::Right;
    else if (code == juce::KeyPress::pageUpKey)
        k.key = sv::Key::PageUp;
    else if (code == juce::KeyPress::pageDownKey)
        k.key = sv::Key::PageDown;
    else if (code == juce::KeyPress::homeKey)
        k.key = sv::Key::Home;
    else if (code == juce::KeyPress::endKey)
        k.key = sv::Key::End;
    else if (code == juce::KeyPress::deleteKey)
        k.key = sv::Key::Delete;
    else if (code == juce::KeyPress::backspaceKey)
        k.key = sv::Key::Backspace;
    else {
        // A character key: JUCE gives a letter's code in upper case.
        const auto c = static_cast<char32_t>(juce::CharacterFunctions::toLowerCase(static_cast<juce::juce_wchar>(code)));
        if (c == 0 || c > 0x7f)
            return std::nullopt;
        k.key = sv::Key::Character;
        k.character = c;
    }
    return k;
}

bool SessionViewPanel::keyPressed(const juce::KeyPress &key) {
    const auto chord = chordOf(key);
    if (!chord)
        return false;
    const auto command = sv::commandForKey(*chord, sv::MainView::Session, keyOptions);
    if (!command)
        return false;
    auto ctx = context;
    ctx.view = sv::MainView::Session;
    auto out = sv::run(*command, model, ctx);
    // The window's general command here (a track title's Delete, ...): the key goes on to the shell.
    if (out.passToShell && out.edits.empty() && out.launches.empty())
        return false;
    if (*command == sv::Command::LaunchSelected)
        enterDown_ = true;
    apply(out);
    return true;
}

bool SessionViewPanel::keyStateChanged(bool isKeyDown) {
    if (isKeyDown || !enterDown_ || juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::returnKey))
        return false;
    enterDown_ = false;
    auto ctx = context;
    ctx.view = sv::MainView::Session;
    auto out = sv::run(sv::Command::ReleaseSelected, model, ctx);
    if (!out.launches.empty())
        apply(out);
    return true;
}

} // namespace adi::ui
