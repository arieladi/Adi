// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Session View in the window's root (TM-SV-05; ADR-0269 d1, d2), headless: the switch between
// the Arrangement and the Session View (Tab, F3, the two-button switch on both views), the view in the
// arrangement's place, its model rebuilt from the song after each change, an edit as one step of
// Undo, a launch as one gesture outside it, and the launcher's status taken each frame. No window,
// no menu and no native peer; pictures with every word masked.
#pragma once

#include "session_schema_fixture.hpp"
#include "session_view_window_fixture.hpp"
#include "ui_picture_compare.hpp"

#include "../src/juce/ui_shell.hpp"
#include "adi/engine/launch_ops.hpp"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace adi::uitest {

namespace session_shell {
inline OpRequest op(const char *type, Payload payload) {
    OpRequest r;
    r.opType = type;
    r.payload = std::move(payload);
    return r;
}
} // namespace session_shell

template <typename Check>
void sessionViewShellChecks(Check check, adi::ui::AppCommands &commands, const std::filesystem::path &dir) {
    namespace sv = adi::ui::session_view;
    using adi::ui::AdiRootComponent;
    using session_shell::op;
    const juce::KeyPress tab(juce::KeyPress::tabKey, 0, 0), f3(juce::KeyPress::F3Key, 0, 0);

    // ---- a song without the Session tables -----------------------------------------------------------
    {
        StoreError err{};
        auto store = Store::create(dir / "session-none.adi", err);
        check(store != nullptr, "a song without the Session tables opens");
        if (!store)
            return;
        // Once the Session storage is active every new song holds the tables, and this part's premise
        // is gone; until then it is today's song.
        if (!store->db().tableExists("clip_slots")) {
            engine::ProjectView view;
            view.refresh(*store);
            ui::OpSubmitter submitter(*store, view);
            ui::TransportMailbox mailbox;
            ui::ViewStateStore persistence(*store);
            ui::SessionState session(*store);
            AdiRootComponent root(view, submitter, mailbox, commands, persistence, session, "session-none");
            root.setSize(1400, 800);
            root.frame();
            check(!root.sessionAvailable() && !root.viewSwitch.isVisible(),
                  "a song that cannot hold a Session View shows no view switch");
            (void)root.keyPressed(tab);
            (void)root.keyPressed(f3);
            root.frame();
            check(root.mainView() == sv::MainView::Arrangement && root.arrangement.isVisible() &&
                      !root.sessionView.isVisible(),
                  "Tab and F3 keep the Arrangement in a song without a Session View");
            check(!root.setMainView(sv::MainView::Session) && root.mainView() == sv::MainView::Arrangement,
                  "asking for its Session View is refused");
        }
    }

    // ---- a song with them: two MIDI tracks, three scenes, a clip in a slot ---------------------------
    StoreError err{};
    auto store = Store::create(dir / "session-shell.adi", err);
    check(store != nullptr, "a song with the Session tables opens");
    if (!store)
        return;
    if (!store->db().tableExists("scenes"))
        test::applySessionSchema(store->db());
    engine::ProjectView view;
    view.refresh(*store);
    ui::OpSubmitter submitter(*store, view);
    {
        std::vector<OpRequest> make;
        make.push_back(op("track.create", {{"id", 1}, {"kind", "midi"}, {"name", "Keys"}}));
        make.push_back(op("track.create", {{"id", 2}, {"kind", "midi"}, {"name", "Bass"}}));
        for (const auto &[id, ord] : std::array<std::pair<int, int>, 3>{{{11, 0}, {12, 1}, {13, 2}}})
            make.push_back(op("scene.create", {{"id", id}, {"ord", ord}}));
        make.push_back(op("clip.create", {{"id", 51}, {"track", 1}, {"kind", "midi"}, {"pos", 0}, {"length", 3840}}));
        const auto made = submitter.submit(std::move(make));
        check(made.ok, "the song's tracks, scenes and clip are made");
        if (!made.ok)
            return;
        const auto slotted = submitter.submit(op("session.setSlotClip", {{"track", 1}, {"scene", 11}, {"clip", 51}}));
        check(slotted.ok, "the clip is put in its slot");
        if (!slotted.ok)
            return;
        // The song's Main track, as a new song has one (Store::create here makes none).
        if (store->db().execAndGet("SELECT count(*) FROM tracks WHERE kind='master'").getInt() == 0) {
            store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(9,'master','Main',2);"
                             "INSERT INTO mixer_strip(track_id) VALUES(9)");
            view.refresh(*store);
        }
    }
    ui::TransportMailbox mailbox;
    ui::ViewStateStore persistence(*store);
    ui::SessionState session(*store);
    AdiRootComponent root(view, submitter, mailbox, commands, persistence, session, "session-shell");
    root.setSize(1400, 800);
    root.frame();
    check(root.sessionAvailable() && root.mainView() == sv::MainView::Arrangement && root.arrangement.isVisible(),
          "a song with the Session tables opens in the Arrangement");
    check(root.viewSwitch.isVisible() && root.viewSwitch.getRight() > root.namesBar.getRight() &&
              root.viewSwitch.getY() >= root.namesBar.getY() &&
              root.viewSwitch.getBottom() <= root.namesBar.getBottom() &&
              root.viewSwitch.getWidth() == adi::ui::ViewSwitch::kWidth,
          "the two-button switch stands at the top right of the tracks, the bar over them narrower by it");
    {
        // The Arrangement's switch: its half lit, the Session's not (words masked: there are none).
        const auto picture = pictureForComparison(juce::Image::RGB, adi::ui::ViewSwitch::kWidth,
                                                  adi::ui::ViewSwitch::kHeight,
                                                  [&](juce::Graphics &g) { root.viewSwitch.paint(g); });
        const auto lit = root.viewSwitch.half(sv::MainView::Arrangement);
        const auto other = root.viewSwitch.half(sv::MainView::Session);
        check(session_window::closeTo(picture.withoutWords.getPixelAt(lit.x + 24, lit.y + lit.h / 2), adi::ui::look::accent) &&
                  !session_window::closeTo(picture.withoutWords.getPixelAt(other.x + 24, other.y + other.h / 2),
                                           adi::ui::look::accent),
              "in the Arrangement the switch lights the Arrangement's half");
        check(root.viewSwitch.halfAt({lit.x + 2, lit.y + 2}) == sv::MainView::Arrangement &&
                  root.viewSwitch.halfAt({other.x + 2, other.y + 2}) == sv::MainView::Session &&
                  !root.viewSwitch.halfAt({1, 1}),
              "each half of the switch is its view");
    }
    const auto arrangementPlace = root.arrangement.getBounds();

    (void)root.keyPressed(tab);
    root.frame();
    check(root.mainView() == sv::MainView::Session && root.sessionView.isVisible() && !root.arrangement.isVisible() &&
              !root.namesBar.isVisible() && !root.mixer.isVisible() && !root.viewSwitch.isVisible(),
          "Tab shows the Session View in place of the Arrangement and its track controls");
    check(root.sessionArea().contains(arrangementPlace) && root.sessionView.getBounds() == root.sessionArea(),
          "the Session View takes the arrangement's place");
    const auto &model = root.sessionView.model;
    check(model.columnCount() == 2 && model.sceneCount() == 3 && model.column(0).track == 1 &&
              model.slot(0, 0).clip == 51 && model.slot(1, 0).clip == 0,
          "the Session View shows the song's tracks, scenes and slots");

    check(root.sessionView.keyPressed(tab) && root.mainView() == sv::MainView::Arrangement &&
              root.arrangement.isVisible() && !root.sessionView.isVisible() && root.viewSwitch.isVisible(),
          "Tab in the Session View goes back to the Arrangement");
    check(root.keyPressed(f3) && root.mainView() == sv::MainView::Session, "F3 switches too");
    root.sessionView.press(session_window::centre(root.sessionView.layout().switchHalf(sv::MainView::Arrangement)), {});
    check(root.mainView() == sv::MainView::Arrangement, "the Session View's switch goes to the Arrangement");
    root.viewSwitch.onView(sv::MainView::Session);
    check(root.mainView() == sv::MainView::Session && root.sessionView.isVisible(),
          "the Arrangement's switch goes to the Session View");
    root.frame();

    // An edit: Insert Scene below the selected scene is one step of Undo, and the view follows it.
    root.sessionView.model.select({sv::Focus::Scene, 0, 11, 0, 11, {}});
    const auto before = submitter.nextUndo();
    check(root.keyPressed(juce::KeyPress('i', juce::ModifierKeys::commandModifier, 0)),
          "Ctrl+I reaches the Session View from the window");
    root.frame();
    const auto after = submitter.nextUndo();
    check(model.sceneCount() == 4 && after && (!before || after->txnId != before->txnId),
          "Insert Scene is one step of Undo and the view shows the new scene");
    check(root.command(adi::ui::AppCommands::Undo), "Undo takes it back");
    root.frame();
    check(model.sceneCount() == 3, "and the view follows the Undo");

    // A launch: one gesture to the launcher, outside Undo.
    std::vector<OpRequest> dispatched;
    root.sessionLauncher.incarnation = [] { return std::uint64_t{7}; };
    root.sessionLauncher.dispatch = [&](std::span<const OpRequest> ops, std::string &) {
        dispatched.assign(ops.begin(), ops.end());
        return true;
    };
    root.frame();
    const auto beforeLaunch = submitter.nextUndo();
    const auto block = root.sessionView.layout().launchBlock(0, 0);
    root.sessionView.press(session_window::centre(block), {});
    root.sessionView.release(session_window::centre(block));
    const auto afterLaunch = submitter.nextUndo();
    check(!dispatched.empty() && engine::isSessionLaunchOperation(dispatched.front().opType),
          "a click on a clip's launch block sends its launch to the launcher");
    check((beforeLaunch.has_value() == afterLaunch.has_value()) &&
              (!beforeLaunch || beforeLaunch->txnId == afterLaunch->txnId),
          "a launch makes no step of Undo");

    // The launcher's status, each frame: the clip plays.
    auto playing = session_window::playingRow(1, 51, 11);
    auto frameHeader = session_window::header();
    frameHeader.trackCount = 1;
    root.sessionLauncher.readStatus = [&](std::span<engine::LaunchTrackStatus> statusRows, engine::LaunchStatusHeader &h) {
        h = frameHeader;
        if (statusRows.empty())
            return false;
        statusRows[0] = playing;
        return true;
    };
    root.frame(); // sizes the status rows
    root.frame(); // reads them
    check(model.slotState(0, 0) == sv::SlotState::Playing && model.transportPlaying(),
          "the launcher's status frame reaches the view each frame");

    // The mixer part: the Mixer View's strips under the columns, Main's under the scenes.
    const bool mixerWas = root.state().mixerView;
    if (!mixerWas)
        check(root.command(adi::ui::AppCommands::ToggleMixerView), "the Mixer is shown");
    root.frame();
    {
        const auto &placed = root.sessionView.layout();
        bool under = placed.mixerHeight() > 0 && root.mixerView.isVisible() &&
                     root.mixerView.getY() == root.sessionArea().getY() + placed.mixerTop() &&
                     root.mixerView.getHeight() == placed.mixerHeight();
        std::size_t columns = 0, mains = 0;
        for (const auto &shown : root.mixerView.strips()) {
            if (!shown->isVisible())
                continue;
            if (const auto c = model.columnOf(shown->track())) {
                under = under && shown->getX() == placed.column(*c).x && shown->getWidth() == placed.column(*c).w;
                ++columns;
            } else if (shown->getX() == placed.mainColumn().x && shown->getWidth() == placed.mainColumn().w) {
                ++mains;
            }
        }
        if (!(under && columns == 2 && mains == 1)) {
            std::fprintf(stderr, "[sessionViewShell] mixer part %d at %d; mixer view %d,%d %dx%d visible %d; area y %d\n",
                         placed.mixerHeight(), placed.mixerTop(), root.mixerView.getX(), root.mixerView.getY(),
                         root.mixerView.getWidth(), root.mixerView.getHeight(), root.mixerView.isVisible() ? 1 : 0,
                         root.sessionArea().getY());
            for (const auto &shown : root.mixerView.strips())
                std::fprintf(stderr, "[sessionViewShell] strip track %lld at %d,%d %dx%d visible %d\n",
                             static_cast<long long>(shown->track()), shown->getX(), shown->getY(), shown->getWidth(),
                             shown->getHeight(), shown->isVisible() ? 1 : 0);
            for (std::size_t c = 0; c < model.columnCount(); ++c)
                std::fprintf(stderr, "[sessionViewShell] column %zu track %lld x %d w %d\n", c,
                             static_cast<long long>(model.column(c).track), placed.column(c).x, placed.column(c).w);
            std::fprintf(stderr, "[sessionViewShell] main x %d w %d\n", placed.mainColumn().x, placed.mainColumn().w);
        }
        check(under && columns == 2 && mains == 1,
              "the mixer strips stand under the Session View's columns, Main's under the scenes");
    }

    // Back to the Arrangement: the arrangement and its controls are back where they were.
    check(root.setMainView(sv::MainView::Arrangement) && root.arrangement.isVisible() && root.namesBar.isVisible() &&
              !root.mixerView.placement,
          "the Arrangement comes back, the Mixer View's strips its own again");
    if (root.state().mixerView != mixerWas)
        (void)root.command(adi::ui::AppCommands::ToggleMixerView);
    root.frame();
    check(root.arrangement.getBounds() == arrangementPlace, "the Arrangement stands where it stood");
}

} // namespace adi::uitest
