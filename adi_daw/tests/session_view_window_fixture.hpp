// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Session View's window (TM-SV-05, ADR-0269 d1 and d2), headless: the panel painted in software
// at the sheet's size, pictures compared with every word masked, and its clicks and keys turned into
// the commands' outcomes. No window, no menu and no native peer.
#pragma once

#include "ui_picture_compare.hpp"

#include "../src/juce/ui_look.hpp"
#include "../src/juce/ui_session.hpp"

#include <array>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

namespace adi::uitest {

namespace session_window {
namespace sv = adi::ui::session_view;
using adi::ui::SessionViewPanel;

// The sheet's Session area is 1576 by 702 at 100 %, its mixer part 342 high.
constexpr int kWidth = 1576, kHeight = 702, kMixer = 342;
// Columns: G (a group holding A and B), A, B, C (armed), D, R (a return); scenes 10, 20, 30, 40.
constexpr std::int64_t G = 1, A = 2, B = 3, C = 4, D = 6, R = 5;
enum Col : std::size_t { cG, cA, cB, cC, cD, cR };

inline sv::ModelInput grid(const std::string &suffix = {}) {
    sv::ModelInput in;
    in.tracks = {{G, sv::ColumnKind::Group, 0, "Drums" + suffix, 3, false, false},
                 {A, sv::ColumnKind::Clips, G, "Kick" + suffix, 5, false, true},
                 {B, sv::ColumnKind::Clips, G, "Perc" + suffix, 7, false, true},
                 {C, sv::ColumnKind::Clips, 0, "Vocals" + suffix, {}, true, false},
                 {D, sv::ColumnKind::Clips, 0, "Pads" + suffix, {}, false, true},
                 {R, sv::ColumnKind::Return, 0, "A Reverb" + suffix, {}, false, false}};
    const std::array<const char *, 4> names{"Intro", "Verse", "", "Chorus"};
    for (std::int64_t s = 0; s < 4; ++s) {
        adi::engine::launch::Scene scene;
        scene.id = 10 * (s + 1);
        scene.order = s;
        scene.name = names[static_cast<std::size_t>(s)][0] ? names[static_cast<std::size_t>(s)] + suffix : std::string();
        in.scenes.push_back(scene);
    }
    in.scenes[1].tempoBpm = 98;
    in.scenes[1].tempoEnabled = true;
    in.slots = {{A, 10, 100, true}, {B, 10, 101, true}, {A, 20, 102, true}, {D, 30, 103, true}, {D, 20, 0, false}};
    in.clips = {{100, "Beat" + suffix, 5, false, adi::engine::LaunchMode::Trigger, false, true, {}},
                {101, "Shaker" + suffix, 9, false, adi::engine::LaunchMode::Trigger, true, true, {}},
                {102, "Fill" + suffix, {}, true, adi::engine::LaunchMode::Trigger, false, true, {}},
                {103, "Strings" + suffix, 11, false, adi::engine::LaunchMode::Gate, false, true, {}}};
    return in;
}

inline adi::engine::LaunchTrackStatus playingRow(std::int64_t track, std::int64_t clip, std::int64_t scene) {
    adi::engine::LaunchTrackStatus s;
    s.track = track;
    s.clip = clip;
    s.scene = scene;
    s.source = adi::engine::LaunchTrackSource::Session;
    s.run = 1;
    s.completedLoops = 2;
    s.loopLengthTicks = 4 * 960;
    return s;
}

inline adi::engine::LaunchStatusHeader header() {
    adi::engine::LaunchStatusHeader h;
    h.incarnation = 7;
    h.transportPlaying = true;
    return h;
}

// A panel laid out at the sheet's size over the grid.
struct Fixture {
    SessionViewPanel panel;
    std::vector<sv::Outcome> outcomes;
    explicit Fixture(const std::string &suffix = {}) {
        panel.model.rebuild(grid(suffix));
        panel.context.incarnation = 7;
        panel.setMixerHeight(kMixer);
        panel.setBounds(0, 0, kWidth, kHeight);
        panel.refresh();
        panel.onOutcome = [this](const sv::Outcome &o) { outcomes.push_back(o); };
    }
    ComparisonPicture picture() {
        return pictureForComparison(juce::Image::RGB, kWidth, kHeight, [this](juce::Graphics &g) { panel.paint(g); });
    }
    void press(int x, int y, juce::ModifierKeys mods = {}) {
        panel.press({x, y}, mods);
        panel.release({x, y});
    }
    std::optional<sv::Outcome> last() const { return outcomes.empty() ? std::nullopt : std::optional{outcomes.back()}; }
};

inline juce::Point<int> centre(const sv::Box &b) { return {b.x + b.w / 2, b.y + b.h / 2}; }
inline juce::Colour at(const ComparisonPicture &p, juce::Point<int> q) { return p.withoutWords.getPixelAt(q.x, q.y); }
inline bool closeTo(juce::Colour a, juce::Colour b, int tolerance = 3) {
    const auto d = [](juce::uint8 x, juce::uint8 y) { return std::abs(static_cast<int>(x) - static_cast<int>(y)); };
    return d(a.getRed(), b.getRed()) <= tolerance && d(a.getGreen(), b.getGreen()) <= tolerance &&
           d(a.getBlue(), b.getBlue()) <= tolerance;
}
inline bool samePixels(const juce::Image &a, const juce::Image &b) {
    if (a.getBounds() != b.getBounds())
        return false;
    for (int y = 0; y < a.getHeight(); ++y)
        for (int x = 0; x < a.getWidth(); ++x)
            if (a.getPixelAt(x, y) != b.getPixelAt(x, y))
                return false;
    return true;
}
// Whether any pixel of a box differs between two pictures (words masked).
inline bool boxChanged(const ComparisonPicture &a, const ComparisonPicture &b, const sv::Box &box) {
    for (int y = box.y; y < box.bottom(); ++y)
        for (int x = box.x; x < box.right(); ++x)
            if (a.withoutWords.getPixelAt(x, y) != b.withoutWords.getPixelAt(x, y))
                return true;
    return false;
}
} // namespace session_window

template <typename Check> void sessionViewWindowChecks(Check check) {
    using namespace session_window;
    namespace look = adi::ui::look;

    // ---- pictures ----------------------------------------------------------------------------------
    {
        Fixture f, renamed("x");
        const auto plain = f.picture();
        const auto again = f.picture();
        const auto other = renamed.picture();
        check(samePixels(plain.raster, again.raster), "session view: the picture is the same each time it is painted");
        check(!samePixels(plain.raster, other.raster) && samePicturePixels(plain, other),
              "session view: names of tracks, clips and scenes are words, and with every word masked the pictures match");

        const auto &l = f.panel.layout();
        check(l.rowsFitting() == 12 && l.rowsShown() == 4, "session view: the sheet's twelve rows, four scenes shown");
        check(closeTo(at(plain, {l.slot(cD, 0).x + 60, l.slot(cD, 0).y + 10}), look::panel) &&
                  closeTo(at(plain, centre(l.slotStop(cD, 0))), look::outline),
              "session view: an empty slot and its Stop square");
        check(closeTo(at(plain, {l.slot(cD, 1).x + 60, l.slot(cD, 1).y + 10}), look::panel) &&
                  closeTo(at(plain, centre(l.slotStop(cD, 1))), look::panel),
              "session view: an empty slot with its Stop removed shows nothing in it");
        const auto armed = at(plain, centre(l.slotStop(cC, 0)));
        check(armed.getRed() > 150 && armed.getGreen() < 120, "session view: an armed track's empty slot shows the record circle");
        check(closeTo(at(plain, {l.slot(cA, 0).x + 90, l.slot(cA, 0).y + 10}), look::paletteColour(5)),
              "session view: a clip at rest in its colour");
        check(closeTo(at(plain, {l.slot(cA, 1).x + 90, l.slot(cA, 1).y + 10}), look::mutedClip),
              "session view: a deactivated clip is grey");
        const auto tri = juce::Point<int>{l.launchBlock(cA, 0).x + 8, l.launchBlock(cA, 0).y + 10};
        check(!closeTo(at(plain, tri), look::play), "session view: the launch triangle of a clip at rest is not green");
        const auto groupSlot = at(plain, {l.slot(cG, 0).x + 22, l.slot(cG, 0).y + 10});
        check(!closeTo(groupSlot, look::panel) && !closeTo(groupSlot, look::paletteColour(5)),
              "session view: a group slot is shaded, neither empty nor the clip's full colour");
        check(closeTo(at(plain, {l.returnBody(cR).x + 50, l.returnBody(cR).y + 100}), look::band),
              "session view: a return has no slots");
        const auto sw = l.switchHalf(adi::ui::session_view::MainView::Session);
        check(closeTo(at(plain, {sw.x + 2, sw.y + 8}), look::accent) &&
                  !closeTo(at(plain, {l.switchHalf(adi::ui::session_view::MainView::Arrangement).x + 2, sw.y + 8}), look::accent),
              "session view: the switch lights its Session half (ADR-0269 d2)");
        check(closeTo(at(plain, {l.followSwitch().x + 3, l.followSwitch().y + 6}), look::accent),
              "session view: the Follow Actions switch is on by default");

        // Playing, queued, recording, selected: each changes its own slot.
        std::array rows{playingRow(A, 100, 10)};
        f.panel.model.applyStatus(rows, header());
        f.panel.refresh();
        const auto playing = f.picture();
        check(closeTo(at(playing, tri), look::play), "session view: a playing clip's triangle is green");
        check(boxChanged(plain, playing, l.status(cA)) && boxChanged(plain, playing, l.scene(0)),
              "session view: the Track Status shows the playing clip and the scene its playing track");
        check(!boxChanged(plain, playing, l.slot(cD, 2)), "session view: a slot that did not change is painted as it was");
        {
            // The pie follows where the loop stands (manual 7.3): a quarter and three quarters differ there.
            auto quarter = playingRow(A, 100, 10);
            quarter.sourceTick = 960;
            std::array one{quarter};
            f.panel.model.applyStatus(one, header());
            f.panel.refresh();
            const auto atQuarter = f.picture();
            quarter.sourceTick = 2880;
            std::array three{quarter};
            f.panel.model.applyStatus(three, header());
            f.panel.refresh();
            const auto atThree = f.picture();
            check(boxChanged(atQuarter, atThree, l.status(cA)) && !boxChanged(atQuarter, atThree, l.slot(cA, 0)),
                  "session view: the Track Status pie follows the loop's position, nothing else changes");
            f.panel.model.applyStatus(rows, header());
            f.panel.refresh();
        }

        auto queued = playingRow(B, 0, 0);
        queued.source = adi::engine::LaunchTrackSource::Arrangement;
        queued.queued = {adi::engine::LaunchQueuedAction::Start, 101, 10, 3840, std::nullopt};
        std::array two{playingRow(A, 100, 10), queued};
        f.panel.model.applyStatus(two, header());
        f.panel.refresh();
        f.panel.setBlinkOn(true);
        const auto on = f.picture();
        f.panel.setBlinkOn(false);
        const auto off = f.picture();
        f.panel.setBlinkOn(true);
        check(boxChanged(on, off, l.launchBlock(cB, 0)) && !boxChanged(on, off, l.launchBlock(cA, 0)),
              "session view: a queued clip's triangle blinks; a playing one does not");

        const std::array targets{adi::engine::launch::SlotKey{C, 30}};
        f.panel.model.applyRecording(adi::engine::launch::SlotRecordingState::Recording, targets);
        f.panel.refresh();
        const auto recording = at(f.picture(), {l.slot(cC, 2).x + 90, l.slot(cC, 2).y + 10});
        check(recording.getRed() > 180 && recording.getGreen() < 120, "session view: a slot recording is red");

        const auto before = f.picture();
        f.press(l.slot(cD, 3).x + 60, l.slot(cD, 3).y + 10);
        const auto selected = f.picture();
        check(f.panel.model.selection().focus == sv::Focus::Slot && f.panel.model.selection().track == D &&
                  f.panel.model.selection().scene == 40,
              "session view: a click on a slot selects it");
        check(boxChanged(before, selected, l.slot(cD, 3)) && !boxChanged(before, selected, l.slot(cD, 2)),
              "session view: the selected slot is outlined");
    }

    // ---- clicks and keys -----------------------------------------------------------------------------
    {
        Fixture f;
        const auto &l = f.panel.layout();
        const auto launch = centre(l.launchBlock(cA, 0));
        f.press(launch.x, launch.y);
        check(f.last() && f.last()->launches.size() == 1 && f.last()->launches[0].opType == "session.launchClip",
              "session view: a click on a clip's triangle launches it");
        f.outcomes.clear();
        f.press(centre(l.sceneLaunch(1)).x, centre(l.sceneLaunch(1)).y);
        check(f.last() && f.last()->launches.size() == 1 && f.last()->launches[0].opType == "session.launchScene",
              "session view: a click on a scene's triangle launches the scene");
        f.press(centre(l.statusStop(cA)).x, centre(l.statusStop(cA)).y);
        check(f.last() && !f.last()->launches.empty() && f.last()->launches[0].opType == "session.stopTrack",
              "session view: a track's Clip Stop button stops it");
        f.press(centre(l.stopAll()).x, centre(l.stopAll()).y);
        check(f.last() && f.last()->launches.size() == 1 && f.last()->launches[0].opType == "session.stopAll",
              "session view: Stop All Clips");
        f.press(centre(l.backToArrangement()).x, centre(l.backToArrangement()).y);
        check(f.last() && f.last()->launches.size() == 1 && f.last()->launches[0].opType == "session.backToArrangement",
              "session view: Back to Arrangement");
        const auto arrangement = centre(l.switchHalf(sv::MainView::Arrangement));
        f.press(arrangement.x, arrangement.y);
        check(f.last() && f.last()->view == sv::MainView::Arrangement && f.last()->launches.empty() && f.last()->edits.empty(),
              "session view: the switch's Arrangement half asks for the Arrangement (ADR-0269 d2)");
        bool quantization = false, follow = false;
        f.panel.onLaunchQuantization = [&] { quantization = true; };
        f.panel.onFollowActions = [&] { follow = true; };
        f.press(centre(l.launchChooser()).x, centre(l.launchChooser()).y);
        f.press(centre(l.followSwitch()).x, centre(l.followSwitch()).y);
        check(quantization && follow, "session view: the strip's Launch chooser and Follow Actions switch reach the owner");

        f.outcomes.clear();
        check(f.panel.keyPressed(juce::KeyPress(juce::KeyPress::tabKey)) && f.last() &&
                  f.last()->view == sv::MainView::Arrangement,
              "session view: Tab switches to the Arrangement");
        f.panel.keyOptions.useTabToMoveFocus = true;
        f.outcomes.clear();
        check(!f.panel.keyPressed(juce::KeyPress(juce::KeyPress::tabKey)) && !f.last(),
              "session view: with Use Tab Key to Move Focus on, Tab is not the switch");
        f.panel.keyOptions.useTabToMoveFocus = false;

        f.press(l.slot(cA, 0).x + 60, l.slot(cA, 0).y + 10);
        check(f.panel.keyPressed(juce::KeyPress(juce::KeyPress::downKey)) && f.panel.model.selection().scene == 20 &&
                  f.panel.model.selection().track == A,
              "session view: Down moves the selection to the next scene");
        f.outcomes.clear();
        check(f.panel.keyPressed(juce::KeyPress(juce::KeyPress::returnKey)) && f.last() && f.last()->launches.size() == 1 &&
                  f.last()->launches[0].opType == "session.launchClip",
              "session view: Enter launches the selected clip");
        f.outcomes.clear();
        check(f.panel.keyPressed(juce::KeyPress('i', juce::ModifierKeys(juce::ModifierKeys::commandModifier), 0)) && f.last() &&
                  !f.last()->edits.empty() && f.last()->edits[0].opType == "scene.create",
              "session view: Ctrl+I inserts a scene, as an edit for the owner to submit");

        // A double-click on an empty slot of a MIDI track makes an empty MIDI clip there (Insert MIDI
        // Clip); on an audio track's empty slot, a clip or the Stop square it asks for nothing.
        f.panel.context.nextClipId = 500;
        f.outcomes.clear();
        f.panel.doubleClick({l.slot(cA, 2).x + 60, l.slot(cA, 2).y + 10});
        const auto made = f.last();
        check(made && made->edits.size() == 3 && made->edits[0].opType == "clip.create" &&
                  made->edits[2].opType == "session.setSlotClip" && made->selection &&
                  made->selection->track == A && made->selection->scene == 30,
              "session view: a double-click on an empty MIDI slot inserts a MIDI clip there, selected");
        f.outcomes.clear();
        f.panel.doubleClick({l.slot(cC, 2).x + 60, l.slot(cC, 2).y + 10});
        f.panel.doubleClick({l.slot(cA, 0).x + 60, l.slot(cA, 0).y + 10});
        f.panel.doubleClick(centre(l.launchBlock(cB, 2)));
        bool asked = false;
        for (const auto &o : f.outcomes)
            asked = asked || !o.edits.empty() || !o.launches.empty();
        check(!asked, "session view: a double-click on an audio track's empty slot, a clip or a Stop square makes nothing");
        f.panel.context.nextClipId = 0;
        const auto chord = SessionViewPanel::chordOf(juce::KeyPress('E', juce::ModifierKeys(juce::ModifierKeys::commandModifier), 0));
        check(chord && chord->key == sv::Key::Character && chord->character == U'e' && chord->command,
              "session view: a letter key reads in lower case with its modifiers");
    }

    // ---- scrolling -----------------------------------------------------------------------------------
    {
        SessionViewPanel panel;
        sv::ModelInput in;
        for (std::int64_t t = 1; t <= 24; ++t)
            in.tracks.push_back({t, sv::ColumnKind::Clips, 0, "T", {}, false, true});
        for (std::int64_t s = 1; s <= 30; ++s) {
            adi::engine::launch::Scene scene;
            scene.id = 100 + s;
            scene.order = s - 1;
            in.scenes.push_back(scene);
        }
        panel.model.rebuild(std::move(in));
        panel.setMixerHeight(kMixer);
        panel.setBounds(0, 0, kWidth, kHeight);
        panel.refresh();
        const auto &l = panel.layout();
        panel.press({l.slot(0, 0).x + 60, l.slot(0, 0).y + 10}, {});
        for (int k = 0; k < 23; ++k)
            panel.keyPressed(juce::KeyPress(juce::KeyPress::rightKey));
        for (int k = 0; k < 20; ++k)
            panel.keyPressed(juce::KeyPress(juce::KeyPress::downKey));
        check(panel.model.selection().track == 24 && panel.model.selection().scene == 121 && panel.layout().columnVisible(23) &&
                  !panel.layout().scene(20).empty() && panel.layout().scrollX() > 0 && panel.layout().firstRow() > 0,
              "session view: the grid scrolls to keep the selection in view");
    }
}

} // namespace adi::uitest
