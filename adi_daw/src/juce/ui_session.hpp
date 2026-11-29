// SPDX-License-Identifier: AGPL-3.0-or-later
//
// The Session View in the window (TM-SV-05), drawn from the agreed sheet (ADR-0269 d1,
// collab/window/design/proposals/session-1) in today's look: the grid of slots with their states,
// the scene column, the Track Status row, the strip with Launch quantization, the Follow Actions
// switch and the two-button switch between the Session and the Arrangement (ADR-0269 d2).
//
// It paints from `session_view::Model` through `session_view::Layout` and does nothing to the
// project itself: a click or a key becomes the commands' `Outcome`, which goes to `onOutcome` for
// the owner to submit (edits as one step of Undo, launches as one gesture outside it). Only the
// selection, which is the window's own state (ADR-0021), it applies itself when no edit comes with
// it. The mixer part below (In/Out, Sends, Mixer) is the existing mixer strips, which the owner
// places under the columns (`Layout::column`, `Layout::mixerTop`).
#pragma once

#include "adi/ui/session_view_commands.hpp"
#include "adi/ui/session_view_layout.hpp"
#include "adi/ui/session_view_model.hpp"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>

namespace adi::ui {

class SessionViewPanel final : public juce::Component {
  public:
    SessionViewPanel();

    /// The view's model. The owner rebuilds it after a load and every commit, undo and redo, and
    /// applies the launcher's status each frame; then calls `refresh`.
    session_view::Model model;
    /// What a command runs with (the Session's launch incarnation, the next clip id, the clipboard).
    session_view::Context context;
    session_view::KeyOptions keyOptions;

    /// After the model changed: lays the view out again where the project changed and repaints
    /// where anything shown changed. Allocation-free when only the live state moved.
    void refresh();
    /// Where the mixer part begins is the owner's: the height it takes below the Track Status row.
    void setMixerHeight(int);
    /// The strip: the global launch quantization's name and the Follow Actions switch.
    void setLaunchQuantization(const juce::String &);
    void setFollowActionsOn(bool);
    /// Queued launches, stops and recordings blink; the owner gives the phase from its clock.
    void setBlinkOn(bool);
    [[nodiscard]] bool blinkOn() const noexcept { return blinkOn_; }

    /// Where the grid stands; scrolled by the wheel, and to keep the selection in view.
    void scrollTo(int x, std::size_t firstRow);
    [[nodiscard]] const session_view::Layout &layout() const noexcept { return layout_; }

    /// What a click or a key asks for, for the owner to submit.
    std::function<void(const session_view::Outcome &)> onOutcome;
    /// The strip's Launch chooser and Follow Actions switch were clicked; the owner opens the
    /// quantization menu or flips the setting (both outside Undo).
    std::function<void()> onLaunchQuantization;
    std::function<void()> onFollowActions;
    /// After the view was laid out again (a new size, a scroll, a new project): the owner moves what
    /// it places under the columns (the mixer strips).
    std::function<void()> onPlaced;
    /// A refusal or a reason, for the Status Bar.
    std::function<void(const std::string &)> onMessage;

    /// A key as the commands read it; nullopt for a key the Session View does not take.
    [[nodiscard]] static std::optional<session_view::KeyChord> chordOf(const juce::KeyPress &);

    void paint(juce::Graphics &) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent &) override;
    void mouseUp(const juce::MouseEvent &) override;
    void mouseDoubleClick(const juce::MouseEvent &) override;
    void mouseWheelMove(const juce::MouseEvent &, const juce::MouseWheelDetails &) override;
    bool keyPressed(const juce::KeyPress &) override;
    bool keyStateChanged(bool isKeyDown) override;

    /// The same path a click takes, for the owner's keys and the tests: what a press at `p` does.
    void press(juce::Point<int> p, const juce::ModifierKeys &);
    void release(juce::Point<int> p);
    /// What a double-click at `p` does: on an empty slot of a MIDI track, Insert MIDI Clip there.
    void doubleClick(juce::Point<int> p);

  private:
    void place();
    void apply(const session_view::Outcome &);
    void keepInView();
    void paintStrip(juce::Graphics &) const;
    void paintColumn(juce::Graphics &, std::size_t c) const;
    void paintSlot(juce::Graphics &, std::size_t c, std::size_t r) const;
    void paintStatus(juce::Graphics &, std::size_t c) const;
    void paintMain(juce::Graphics &) const;
    [[nodiscard]] juce::Colour trackColour(std::size_t c) const;
    [[nodiscard]] juce::Colour clipColour(std::size_t c, std::size_t r) const;

    session_view::Layout layout_;
    int mixerHeight_ = 0, scrollX_ = 0;
    std::size_t firstRow_ = 0;
    juce::String launchQuantization_{"1 Bar"};
    bool followActions_ = true, blinkOn_ = true;
    std::uint64_t project_ = ~0ull, live_ = ~0ull, selection_ = ~0ull;
    // A launch held down: Gate and Repeat clips need the release edge (manual 16.7).
    std::optional<std::pair<std::size_t, std::size_t>> heldLaunch_;
    bool enterDown_ = false;
};

/// The two-button switch as the sheet draws it (ADR-0269 d2): the group, the lit half in the accent,
/// the Session half's three columns and the Arrangement half's three lanes. `sw` is the whole
/// switch, the halves inside it; `lit` is the view shown.
void paintViewSwitch(juce::Graphics &, const session_view::Box &sw, const session_view::Box &sessionHalf,
                     const session_view::Box &arrangementHalf, session_view::MainView lit);

/// The same switch at the top right of the Arrangement's tracks (ADR-0269 d2), the Arrangement lit.
/// Its size is the sheet's (58 by 20); the owner places it and shows it while the song can hold a
/// Session View.
class ViewSwitch final : public juce::Component, public juce::SettableTooltipClient {
  public:
    ViewSwitch();
    static constexpr int kWidth = 58, kHeight = 20;
    /// The half under a point of the switch, if any.
    [[nodiscard]] std::optional<session_view::MainView> halfAt(juce::Point<int>) const noexcept;
    [[nodiscard]] session_view::Box half(session_view::MainView) const noexcept;
    /// A click on a half asks for its view.
    std::function<void(session_view::MainView)> onView;
    void paint(juce::Graphics &) override;
    void mouseDown(const juce::MouseEvent &) override;
};

} // namespace adi::ui
