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
#include "adi/applied_batches.hpp"
#include "adi/engine/launch_ops.hpp"
#include "adi/ops.hpp"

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

    // Capture and Insert Scene (Ctrl+Shift+I): from the launcher's status and its publication, a new
    // scene below the selected one with a copy of the playing clip; one step of Undo; the new scene
    // selected. Without the launcher's own commit the edit lands alone.
    {
        root.sessionView.model.select({sv::Focus::Scene, 0, 11, 0, 11, {}});
        const juce::KeyPress capture('i', juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier, 0);
        check(root.keyPressed(capture) && model.sceneCount() == 3,
              "without the launcher's publication Capture and Insert Scene is refused and changes nothing");
        frameHeader.revision = 1; // a completed render's status
        std::uint64_t publishedSequence = 0;
        std::optional<std::int64_t> publishedHead;
        root.sessionLauncher.publication = [&](std::uint64_t &sequence, std::optional<std::int64_t> &head) {
            sequence = publishedSequence;
            head = publishedHead;
            return true;
        };
        publishedSequence = appliedSource(*store).sequence() + 1;
        publishedHead = OpJournal(*store).headSeq();
        const auto beforeCapture = submitter.nextUndo();
        (void)root.keyPressed(capture);
        root.frame();
        check(model.sceneCount() == 3 && submitter.nextUndo().has_value() == beforeCapture.has_value(),
              "a graph built from another state of the song refuses the capture");
        publishedSequence = appliedSource(*store).sequence();
        check(root.keyPressed(capture), "Ctrl+Shift+I reaches the Session View from the window");
        root.frame();
        const auto captured = submitter.nextUndo();
        const auto row = model.rowOf(model.selection().scene);
        check(model.sceneCount() == 4 && model.scene(1).id != 11 && model.scene(1).id != 12 &&
                  model.slot(0, 1).clip != 0 && model.slot(0, 1).clip != 51 && model.slot(1, 1).clip == 0,
              "Capture and Insert Scene puts a copy of the playing clip in a new scene below the selected one");
        check(model.selection().focus == sv::Focus::Scene && row && *row == 1, "the new scene is selected");
        check(captured && (!beforeCapture || captured->txnId != beforeCapture->txnId) &&
                  captured->label == "Capture and Insert Scene",
              "the capture is one step of Undo");
        check(root.command(adi::ui::AppCommands::Undo), "Undo takes the capture back");
        root.frame();
        check(model.sceneCount() == 3 && model.slot(0, 0).clip == 51, "and the scenes are as they were");
        frameHeader.revision = 0;
    }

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

        // A title dragged in the Session mixer reads the strips where they stand (Live moves the track,
        // as in its Mixer): the drop places come from the placed columns, the gap between two columns
        // the left one's, a drop line in that gap.
        const auto keys = placed.column(0), bass = placed.column(1);
        const auto afterKeys = root.mixerView.trackDropAt(keys.right(), false);
        const auto beforeBass = root.mixerView.trackDropAt(bass.x + 2, false);
        const auto afterBass = root.mixerView.trackDropAt(bass.right() - 3, false);
        if (afterKeys.target.before != 2 || beforeBass.target.before != 2 || afterBass.target.before != 0)
            std::fprintf(stderr, "[sessionViewShell] drops: after Keys %lld/%lld x %d, before Bass %lld/%lld x %d, after Bass %lld/%lld x %d\n",
                         static_cast<long long>(afterKeys.target.parent), static_cast<long long>(afterKeys.target.before),
                         afterKeys.x, static_cast<long long>(beforeBass.target.parent),
                         static_cast<long long>(beforeBass.target.before), beforeBass.x,
                         static_cast<long long>(afterBass.target.parent), static_cast<long long>(afterBass.target.before),
                         afterBass.x);
        check(afterKeys.target.parent == 0 && afterKeys.target.before == 2 && beforeBass.target.parent == 0 &&
                  beforeBass.target.before == 2 && afterKeys.x == keys.right() + 1 && beforeBass.x == bass.x - 1,
              "in the Session mixer the right of one column and the left of the next drop before the next track, "
              "the line in the gap between them");
        check(afterBass.target.parent == 0 && afterBass.target.before == 0 && afterBass.x == bass.right() + 1,
              "past the last track's column a title drops after it");

        // The drag itself: Keys' title onto Bass's right half moves Keys after Bass, one step of Undo.
        adi::ui::MixerStrip *keysStrip = nullptr;
        for (const auto &shown : root.mixerView.strips())
            if (shown->isVisible() && shown->track() == 1)
                keysStrip = shown.get();
        check(keysStrip != nullptr, "Keys has its strip in the Session mixer");
        if (keysStrip != nullptr) {
            const auto left = juce::ModifierKeys::leftButtonModifier;
            const juce::Point<float> grab{20.f, 8.f};
            // In the strip's own coordinates: it stands at Keys' column.
            const juce::Point<float> drop{static_cast<float>(bass.right() - 3 - keys.x), grab.y};
            const auto now = juce::Time::getCurrentTime();
            const auto mouse = juce::Desktop::getInstance().getMainMouseSource();
            const juce::MouseEvent press{mouse, grab, left, 1.f, 0.f, 0.f, 0.f, 0.f, keysStrip, keysStrip, now, grab,
                                         now, 1, false};
            const juce::MouseEvent dragged{mouse, drop, left, 1.f, 0.f, 0.f, 0.f, 0.f, keysStrip, keysStrip, now, grab,
                                           now, 1, true};
            const juce::MouseEvent released{mouse, drop, {}, 1.f, 0.f, 0.f, 0.f, 0.f, keysStrip, keysStrip, now, grab,
                                            now, 1, true};
            const auto beforeMove = submitter.nextUndo();
            keysStrip->mouseDown(press);
            keysStrip->mouseDrag(dragged);
            check(model.column(0).track == 1, "dragging a title in the Session mixer only previews the move");
            keysStrip->mouseUp(released);
            root.frame();
            const auto afterMove = submitter.nextUndo();
            check(model.columnCount() == 2 && model.column(0).track == 2 && model.column(1).track == 1 && afterMove &&
                      (!beforeMove || afterMove->txnId != beforeMove->txnId),
                  "releasing it on Bass's right half moves Keys after Bass, and the Session View's columns follow");
            check(root.command(adi::ui::AppCommands::Undo), "Undo takes the move back");
            root.frame();
            check(model.column(0).track == 1 && model.column(1).track == 2, "and the columns are as they were");
        }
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
