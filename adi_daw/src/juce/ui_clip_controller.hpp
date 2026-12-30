// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/controller_data.hpp"
#include "adi/clip_modulation.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace adi::engine { struct ClipNode; }
namespace adi::ui {
class ClipViewPanel;

class AudioEnvelopeEditor final : public juce::Component {
public:
    explicit AudioEnvelopeEditor(ClipViewPanel&);
    ~AudioEnvelopeEditor() override;
    void sync();
    bool dragCurrent() const noexcept;
    void cancelDrag();
    void visibilityChanged() override { if(!isVisible())cancelDrag(); }
    bool choose(clip_mod::Lane);
    bool toggleLink();
    bool toggleLoop();
    juce::Rectangle<int> plotArea() const noexcept;
    void resized() override;
    void paint(juce::Graphics&) override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;
    bool keyPressed(const juce::KeyPress&) override;
    [[nodiscard]] bool hasSelectedBreakpoint() const noexcept;
    bool deleteSelectedBreakpoint();
private:
    // Hears every mouse-down in the application, also one that takes no keyboard focus.
    struct ClickElsewhere final : juce::MouseListener {
        explicit ClickElsewhere(AudioEnvelopeEditor& owner) : editor(owner) {}
        void mouseDown(const juce::MouseEvent&) override;
        AudioEnvelopeEditor& editor;
    };
    ClipViewPanel& panel_;
    clip_mod::Lane lane_=clip_mod::Gain;
    clip_mod::Envelope data_;
    juce::ComboBox chooser_;
    juce::TextButton link_{"Linked"}, loop_{"Loop"}, clear_{"Clear Envelope"};
    std::array<juce::Label,4> fields_;
    std::optional<std::size_t> selected_;
    std::int64_t clip_=0, extent_=1;
    bool dragging_=false, movingExisting_=false;
    std::uint64_t dragGeneration_=0;
    juce::Point<float> lastPointer_;
    ClickElsewhere elsewhere_;
    bool commit();
    void changeRegion(std::size_t);
    juce::Point<float> position(const AutomationPoint&) const noexcept;
};


// One MIDI clip controller envelope, read from the published clip snapshot.
// A click or drag owns an uncommitted breakpoint until release.
class ClipControllerEditor final : public juce::Component {
public:
    explicit ClipControllerEditor(ClipViewPanel&);
    void setClip(std::shared_ptr<const engine::ClipNode>);
    bool chooseLane(std::int64_t laneId);
    bool chooseController(int channel, int controller);
    [[nodiscard]] const controllers::Lane* lane() const noexcept;
    [[nodiscard]] juce::Rectangle<int> plotArea() const noexcept;
    [[nodiscard]] juce::Point<float> pointPosition(const controllers::Point&) const noexcept;
    bool clearEnvelope();
    void cancelGesture();
    [[nodiscard]] bool hasSelectedBreakpoint() const noexcept;
    bool deleteSelectedBreakpoint();

    void paint(juce::Graphics&) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;
    bool keyPressed(const juce::KeyPress&) override;
private:
    [[nodiscard]] std::pair<std::int64_t, std::int64_t> window() const noexcept;
    [[nodiscard]] const controllers::Point* pointAt(juce::Point<float>) const;
    [[nodiscard]] controllers::Point at(controllers::Point, const juce::MouseEvent&) const;
    bool deletePoints(std::span<const std::uint64_t>);
    void openControllerMenu();
    void updateChooserSelection();
    void rebuildPoints();

    ClipViewPanel& panel_;
    juce::ComboBox chooser_;
    juce::TextButton clear_{"Clear Envelope"};
    std::shared_ptr<const engine::ClipNode> clip_;
    int channel_ = 0, controller_ = 1;
    std::uint64_t selected_ = 0;
    std::vector<const controllers::Point*> points_;
    std::optional<controllers::Point> gesture_;
    std::optional<std::int64_t> gestureHead_;
    juce::Point<float> pressed_;
    bool pressMoved_ = false; // the press has moved past the shared drag threshold (movedPastSlop)
};

} // namespace adi::ui
