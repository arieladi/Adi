// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/groove.hpp"
#include "ui_controls.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
namespace adi::ui {
class AdiRootComponent;
class GroovePoolView final : public juce::Component, public juce::DragAndDropTarget {
public:
    using Id = std::int64_t;
    explicit GroovePoolView(AdiRootComponent&);
    void enable();
    void frame();
    bool available = false, open = false;
    void resized() override;
    void paint(juce::Graphics&) override;
    bool isInterestedInDragSource(const SourceDetails&) override;
    void itemDropped(const SourceDetails&) override;
    bool extract(Id clip, Id replace = 0);
    bool commit(Id clip);
    bool makeClip(Id key, Id track, Id position, const juce::String& file);
    bool swap(Id groove, Id clip);
    bool audition(Id key);
    bool swapping() const { return swapId_ || swapClip_; }
    bool forClip(Id clip) const { return pool_.assignments.contains(clip); }
    bool write(Id, const groove::Pattern&);
    bool setAmount(double);
    bool tableSelected() const;
    bool keyboardMenu();
    bool removeSelected();
    std::optional<groove::Pattern> patternFor(Id key) const;
    const groove::Pool& pool() const { return pool_; }
    ValueSlider amount;
private:
    struct Table final : juce::Component {
        explicit Table(GroovePoolView& p) : panel(p) {}
        GroovePoolView& panel;
        Id selected = 0;
        int field = -1;
        groove::Pattern preview;
        double original = 0;
        juce::Point<float> pointer; // where the last preview was read
        void paint(juce::Graphics&) override;
        void mouseDown(const juce::MouseEvent&) override;
        void mouseDrag(const juce::MouseEvent&) override;
        void mouseUp(const juce::MouseEvent&) override;
        bool keyPressed(const juce::KeyPress&) override;
    };
    AdiRootComponent& root_;
    juce::Viewport viewport_;
    Table table_{*this};
    groove::Pool pool_;
    juce::TextButton swap_{"Swap"};
    std::optional<std::uint64_t> seen_;
    Id swapId_ = 0, swapClip_ = 0;
    juce::PopupMenu tableMenu();
    bool remove(Id);
};
}
