// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/ui/midi_tools.hpp"
#include <juce_gui_basics/juce_gui_basics.h>

namespace adi::ui {
class ClipViewPanel;

// SC-243. The settings live with the open document, independent of project
// history and of the temporary clip image used for Auto Apply.
class MidiToolPanel final : public juce::Component {
  public:
    explicit MidiToolPanel(ClipViewPanel&);
    void showTool(bool generate);
    const engine::ClipDetails* image() const noexcept;
    bool finish();
    void cancel();
    bool apply();
    bool keyPressed(const juce::KeyPress&) override;
    void paint(juce::Graphics&) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;

    juce::TextButton reset{"Reset"}, automatic{"Auto Apply"}, accept{"Apply"};
    juce::TextButton pattern{"Pattern"}, voices{"Voices"};
    struct DiagramButton final : juce::TextButton {
        void paintButton(juce::Graphics&, bool highlighted, bool down) override;
    };
    DiagramButton randomize, up, down;
    juce::ComboBox division;
    juce::Slider low, high, amount, offset;
    std::array<DiagramButton, 4> enabled;
    std::array<juce::Slider, 4> pitch, velocity, rotation;
    juce::Rectangle<int> graph() const;
  private:
    ClipViewPanel& panel_;
    midi_tools::Shaper shaper_;
    midi_tools::Euclidean rhythm_;
    midi_tools::Preview preview_;
    bool generate_ = false, voices_ = false;
    std::array<bool, 2> autoApply_{true, true};
    std::optional<std::size_t> dragging_;
    juce::Random random_;
    void sync();
    void change();
    void transpose(int);
    void movePoint(juce::Point<int>);
    bool prepare();
};
} // namespace adi::ui
