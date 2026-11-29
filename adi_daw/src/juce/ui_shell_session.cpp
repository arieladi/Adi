// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The root's side of the Session View (TM-SV-05; ADR-0269 d1, d2): the view shown in place of the
// arrangement, its track controls and the Mixer View; the switch between the two views (Tab, F3, the
// two-button switch); the model rebuilt after each change of the project and the launcher's status
// taken each frame; and what the view asks for submitted: edits as one step of Undo, launches as one
// gesture outside it.
#include "ui_shell.hpp"

#include "adi/engine/capture_scene.hpp"
#include "adi/engine/launch_store.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "adi/transport_settings.hpp"
#include "adi/ui/session_view_edits.hpp"

#include <algorithm>
#include <array>
#include <exception>
#include <span>
#include <string>

namespace adi::ui {
namespace sv = session_view;

namespace {
// Live's Global Quantization chooser, in Live's order (manual 7.6), by the setting's code.
constexpr std::array<const char *, 14> kQuantizationNames{"None", "8 Bars", "4 Bars", "2 Bars", "1 Bar",
                                                          "1/2",  "1/2T",   "1/4",    "1/4T",   "1/8",
                                                          "1/8T", "1/16",   "1/16T",  "1/32"};
// A new Set's Global Quantization is 1 Bar (Live's default).
constexpr auto kDefaultQuantization = LaunchQuantization::Bar;
// Queued launches, stops and recordings blink on the window's clock: on and off every 250 ms. Live's
// rate is a reading owed (the session window log, "For the director" C).
constexpr std::int64_t kBlinkMs = 250;

const char *quantizationName(LaunchQuantization q) noexcept {
    const auto code = static_cast<std::size_t>(q);
    return code < kQuantizationNames.size() ? kQuantizationNames[code] : kQuantizationNames[4];
}
} // namespace

void AdiRootComponent::wireSessionView() {
    addChildComponent(sessionView);
    addChildComponent(viewSwitch);
    sessionView.onOutcome = [this](const sv::Outcome &out) { (void)submitSessionOutcome(out); };
    sessionView.onMessage = [this](const std::string &message) { say(message); };
    sessionView.onLaunchQuantization = [this] { chooseLaunchQuantization(); };
    sessionView.onFollowActions = [this] {
        // Live's Follow Actions switch: a setting of the Set, outside Undo, as Play is.
        OpRequest request;
        request.opType = "session.setFollowActionsEnabled";
        request.payload = Payload::object();
        request.payload["on"] = !followActionsOn_;
        if (const auto result = submitter_.submit(std::move(request)); !result) {
            fail(result.error);
            return;
        }
        if (afterEdit)
            afterEdit();
        rebuildSessionView();
    };
    viewSwitch.onView = [this](sv::MainView v) { (void)setMainView(v); };
    // The strips under the columns follow the grid's scroll and layout.
    sessionView.onPlaced = [this] {
        if (mixerView.placement)
            mixerView.placeAgain();
    };
}

bool AdiRootComponent::songHoldsSession() noexcept {
    try {
        return editStore().db().tableExists("clip_slots");
    } catch (const std::exception &) {
        return false;
    }
}

void AdiRootComponent::rebuildSessionView() {
    auto &store = editStore();
    sessionAvailable_ = songHoldsSession();
    sessionGeneration_ = view_.generation();
    if (!sessionAvailable_) {
        sessionView.model.rebuild({});
        sessionView.refresh();
        return;
    }
    // Read on the message thread from the store the edits go to; a song the view cannot read shows
    // what it last could, and the Status Bar says why.
    try {
        const auto projectRows = rows::readModel(store);
        sessionView.model.rebuild(sv::modelInput(projectRows, engine::launch::readLaunchData(store, projectRows)));
        const auto saved = readTransportSettings(store);
        launchQuantization_ = saved.launchQuantization;
        followActionsOn_ = saved.followActionsEnabled;
    } catch (const std::exception &e) {
        fail(std::string("The Session View could not read the song: ") + e.what());
    }
    sessionView.setLaunchQuantization(quantizationName(launchQuantization_.value_or(kDefaultQuantization)));
    sessionView.setFollowActionsOn(followActionsOn_);
    const auto now = view_.current();
    sessionView.context.nextClipId = now ? audio_drop_detail::newClipId(*now) : 0;
    // A new Session MIDI clip is one bar of the song's meter (its first: a slot has no place in the
    // song's time); 4/4 until the arrangement has read the meters.
    if (const auto *meters = arrangement.geometry.meters; meters != nullptr && !meters->empty())
        sessionView.context.barTicks = std::max<std::int64_t>(1, meters->front().barTicks());
    sessionView.context.clipboard = sessionClipboard_ ? &*sessionClipboard_ : nullptr;
    sessionView.keyOptions.useTabToMoveFocus = commands_.tabMovesFocus();
    sessionView.refresh();
}

bool AdiRootComponent::setMainView(sv::MainView v) {
    if (v == mainView_)
        return true;
    if (v == sv::MainView::Session) {
        rebuildSessionView();
        if (!sessionAvailable_)
            return fail("This song has no Session View: it cannot hold scenes yet.");
        // The docked Mix View stands where both views stand; the Session View takes the place back,
        // as the Arrangement's own button does.
        if (state_.mixView && !state_.mixViewDetached && !setMixView(false, false))
            return false;
    }
    mainView_ = v;
    resized();
    if (v == sv::MainView::Session)
        focusIfShowing(sessionView);
    dirty_.mark(DirtySet::All);
    return true;
}

bool AdiRootComponent::sessionViewKey(const juce::KeyPress &key) {
    const auto chord = SessionViewPanel::chordOf(key);
    if (!chord || (chord->key != sv::Key::Tab && chord->key != sv::Key::F3))
        return false;
    sv::KeyOptions options;
    options.useTabToMoveFocus = commands_.tabMovesFocus();
    const auto asked = sv::commandForKey(*chord, mainView_, options);
    // A song without the Session tables keeps today's keys: Tab does nothing, F3 nothing.
    if (!asked || *asked != sv::Command::ToggleView || !sessionAvailable_)
        return false;
    (void)setMainView(sv::toggled(mainView_));
    return true;
}

bool AdiRootComponent::placeSessionView(juce::Rectangle<int> area) {
    const bool showing = mainView_ == sv::MainView::Session && sessionAvailable_;
    if (!showing) {
        sessionView.setVisible(false);
        sessionArea_ = {};
        // The Mixer View's strips side by side again, where the Arrangement put them.
        if (mixerView.placement) {
            mixerView.placement = nullptr;
            mixerView.placedWheel = nullptr;
            mixerView.placeAgain();
        }
        return false;
    }
    for (auto *child : std::initializer_list<juce::Component *>{&arrangement, &arrangement.overview, &namesBar, &mixer,
                                                                 &strip, &mixerView, &mixerViewResizer})
        child->setVisible(false);
    viewSwitch.setVisible(false);
    sessionArea_ = area;
    sessionView.setBounds(area);
    // Live's Session mixer: the Mixer View's switch and height, its strips under the columns (In/Out,
    // Sends and Mixer as the Mixer View shows them), Main's under the scenes. The slot area keeps the
    // titles, the strip and a few rows above it.
    const int mixerPart =
        state_.mixerView ? std::clamp(state_.mixerViewHeight, 120, std::max(120, area.getHeight() - 160)) : 0;
    sessionView.setMixerHeight(mixerPart);
    sessionView.setVisible(true);
    const auto &layout = sessionView.layout();
    if (layout.mixerHeight() <= 0) {
        mixerView.placement = nullptr;
        mixerView.placedWheel = nullptr;
        return true;
    }
    mixerView.placement = [this](std::int64_t track) -> std::optional<juce::Rectangle<int>> {
        const auto &placed = sessionView.layout();
        sv::Box box;
        if (const auto c = sessionView.model.columnOf(track)) {
            box = placed.column(*c);
            const auto trackSpace = placed.trackArea();
            // A track scrolled even partly out of the area left of the returns has no strip shown.
            if (!placed.columnVisible(*c) ||
                (sessionView.model.column(*c).kind != sv::ColumnKind::Return &&
                 (box.x < trackSpace.x || box.right() > trackSpace.right())))
                return std::nullopt;
        } else if (const auto *shown = reader_ ? reader_->findTrack(track) : nullptr;
                   shown != nullptr && shown->kind == "master") {
            box = placed.mainColumn();
        } else {
            return std::nullopt;
        }
        return juce::Rectangle<int>(box.x, 0, box.w, placed.mixerHeight());
    };
    mixerView.placedWheel = [this](const juce::MouseEvent &e, const juce::MouseWheelDetails &w) {
        sessionView.mouseWheelMove(e.getEventRelativeTo(&sessionView), w);
    };
    mixerView.setBounds(area.getX(), area.getY() + layout.mixerTop(), area.getWidth(), layout.mixerHeight());
    mixerView.setVisible(true);
    mixerView.toFront(false);
    mixerView.placeAgain();
    return true;
}

void AdiRootComponent::sessionFrame() {
    // Whether the song holds the Session tables is read once, on the first frame: no edit makes or
    // drops them (a migration on opening does), and a frame of the Arrangement reads no store and
    // allocates nothing. While the Session View is shown it is rebuilt after each change.
    if (const auto latest = view_.generation(); sessionGeneration_ == ~0ull) {
        sessionAvailable_ = songHoldsSession();
        sessionGeneration_ = latest;
        if (sessionAvailable_)
            resized();
    } else if (latest != sessionGeneration_ && mainView_ == sv::MainView::Session) {
        rebuildSessionView();
        if (!sessionAvailable_) {
            mainView_ = sv::MainView::Arrangement;
            resized();
        }
    }
    if (mainView_ != sv::MainView::Session || !sessionView.isVisible())
        return;
    if (sessionLauncher.readStatus) {
        engine::LaunchStatusHeader header;
        if (sessionLauncher.readStatus(sessionStatus_, header))
            (void)sessionView.model.applyStatus(
                std::span<const engine::LaunchTrackStatus>(sessionStatus_.data(), header.trackCount), header);
        else if (header.trackCount > sessionStatus_.size())
            sessionStatus_.resize(header.trackCount); // only when the tracks grew: read again next frame
    }
    sessionView.context.incarnation = sessionLauncher.incarnation ? sessionLauncher.incarnation() : 0;
    sessionView.setBlinkOn((input.ms() / kBlinkMs) % 2 == 0);
    sessionView.refresh();
}

bool AdiRootComponent::submitSessionOutcome(const sv::Outcome &out) {
    // The panel has said the refusal already.
    if (!out.refusal.empty())
        return false;
    if (out.clipboard) {
        // The clips' images are taken now, before a Cut's edit takes the clips away.
        sessionClipboard_ = *out.clipboard;
        std::string why;
        if (!sv::snapshotClipboard(editStore(), *sessionClipboard_, why))
            return fail(why);
        sessionView.context.clipboard = &*sessionClipboard_;
    }
    bool ok = true;
    if (!out.edits.empty() || !out.copies.empty()) {
        if (out.copies.empty()) {
            ok = submitEdits(out.edits);
        } else {
            auto prepared = sv::prepareEdit(editStore(), out, sessionClipboard_ ? &*sessionClipboard_ : nullptr);
            if (!out.label.empty() && !prepared.requests.empty())
                prepared.requests.front().label = out.label;
            ok = commitEdit(std::move(prepared));
        }
        if (!ok)
            return false;
        // The selection an edit names is of what it made: applied after the rebuild it brings.
        rebuildSessionView();
        if (out.selection)
            sessionView.model.select(*out.selection);
        sessionView.refresh();
    }
    if (!out.launches.empty()) {
        if (!sessionLauncher.dispatch)
            return fail("Launching needs the audio engine, which this window has not been given.");
        std::string why;
        if (!sessionLauncher.dispatch(out.launches, why))
            return fail(why.empty() ? std::string("The launch was refused.") : why);
    }
    if (out.capture && !captureAndInsertScene(*out.capture))
        return false;
    if (out.rename)
        say("Renaming in the Session View waits for its name editor.");
    if (out.recordInto)
        say("Session Record into a slot is not wired into the window yet.");
    // A slot or a title selected selects its track for the window, as Live's Device View follows it.
    if (out.selection && out.selection->track != 0 &&
        (out.selection->focus == sv::Focus::Slot || out.selection->focus == sv::Focus::Track) &&
        out.selection->track != session_.selection().track) {
        auto picked = arrangement.geometry.selection;
        picked.track = out.selection->track;
        picked.toTrack = 0;
        picked.picked.clear();
        picked.clearMaterial();
        arrangement.geometry.selection = picked;
        publishSelection(SelectionOrigin::Other);
    }
    if (out.view)
        return setMainView(*out.view);
    return true;
}

bool AdiRootComponent::captureAndInsertScene(const sv::CaptureRequest &request) {
    // Live's Capture and Insert Scene: a new scene below the selected one holding copies of the clips
    // playing now, the playing slots handed over to the copies without a retrigger; one step of Undo.
    if (!sessionLauncher.readStatus || !sessionLauncher.publication)
        return fail("Capture and Insert Scene needs the audio engine, which this window has not been given.");
    engine::LaunchStatusHeader header;
    bool read = sessionLauncher.readStatus(sessionStatus_, header);
    if (!read && header.trackCount > sessionStatus_.size()) {
        sessionStatus_.resize(header.trackCount); // the tracks grew since the last frame
        read = sessionLauncher.readStatus(sessionStatus_, header);
    }
    if (!read)
        return fail("Capture and Insert Scene could not read what is playing now.");
    engine::SceneCaptureSnapshot snapshot;
    snapshot.header = header;
    snapshot.tracks = std::span<const engine::LaunchTrackStatus>(
        sessionStatus_.data(), std::min<std::size_t>(header.trackCount, sessionStatus_.size()));
    snapshot.currentIncarnation = sessionLauncher.incarnation ? sessionLauncher.incarnation() : 0;
    if (!sessionLauncher.publication(snapshot.publishedSequence, snapshot.publishedHead))
        return fail("Capture and Insert Scene waits for the audio engine to take the latest change.");
    auto prepared = engine::prepareCaptureAndInsertScene(editStore(), snapshot, request.belowScene);
    if (!prepared.edit.ok) {
        // The engine's reasons, in the Status Bar's words.
        const auto &why = prepared.edit.error;
        if (why.find("currently running") != std::string::npos)
            return fail("Capture and Insert Scene needs clips playing in the Session View.");
        if (why.find("differ") != std::string::npos || why.find("stale") != std::string::npos)
            return fail("Capture and Insert Scene waits for the audio engine to take the latest change.");
        return fail("Capture and Insert Scene: " + why);
    }
    if (!prepared.edit.requests.empty())
        prepared.edit.requests.front().selBefore = session_.advisory();
    std::string handover;
    const auto result = submitter_.commitPrepared(prepared.edit.requests, [&](Store &store, Actor actor) {
        if (sessionLauncher.commitCapture)
            return sessionLauncher.commitCapture(store, prepared, actor, handover);
        return engine::commitCaptureAndInsertScene(store, prepared, actor);
    });
    if (!edited(result))
        return false;
    // The new scene selected, as Live selects it.
    rebuildSessionView();
    if (sessionView.model.rowOf(prepared.scene)) {
        sv::Selection picked;
        picked.focus = sv::Focus::Scene;
        picked.scene = prepared.scene;
        picked.anchorScene = prepared.scene;
        sessionView.model.select(picked);
    }
    sessionView.refresh();
    if (!handover.empty())
        say("The scene is captured; the playing clips stay where they were launched: " + handover);
    return true;
}

void AdiRootComponent::chooseLaunchQuantization() {
    juce::PopupMenu menu;
    const auto chosen = static_cast<std::int64_t>(launchQuantization_.value_or(kDefaultQuantization));
    const SafePointer<AdiRootComponent> safe(this);
    for (std::size_t code = 0; code < kQuantizationNames.size(); ++code) {
        const auto value = static_cast<std::int64_t>(code);
        menu.addItem(kQuantizationNames[code], true, value == chosen, [safe, value] {
            if (!safe)
                return;
            // Live's Global Quantization: a setting of the Set, outside Undo.
            OpRequest request;
            request.opType = "transport.setLaunchQuantization";
            request.payload = Payload::object();
            request.payload["code"] = value;
            if (const auto result = safe->submitter_.submit(std::move(request)); !result) {
                safe->fail(result.error);
                return;
            }
            if (safe->afterEdit)
                safe->afterEdit();
            safe->rebuildSessionView();
        });
    }
    const auto chooser = sessionView.layout().launchChooser();
    menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetScreenArea(
        sessionView.localAreaToGlobal(juce::Rectangle<int>(chooser.x, chooser.y, chooser.w, chooser.h))));
}

} // namespace adi::ui
