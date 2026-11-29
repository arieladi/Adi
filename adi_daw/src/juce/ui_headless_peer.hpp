// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <memory>
#include <utility>
#include <vector>

namespace adi::ui {
// This peer exercises JUCE's input dispatch and supplies test geometry and focus.
class UiHeadlessPeer : public juce::ComponentPeer {
  public:
    explicit UiHeadlessPeer(juce::Component &c) : ComponentPeer(c, 0), bounds(c.getBounds()) {
#if JUCE_LINUX || JUCE_BSD
        // X11 defines the cursor as part of synthetic mouse dispatch. Give it an unmapped handle
        // while leaving the fixture's component tree, focus and input on this software peer.
        if (!juce::Desktop::getInstance().isHeadless()) {
            cursorTarget = std::make_unique<juce::Component>();
            cursorTarget->setSize(1, 1);
            cursorTarget->addToDesktop(windowIsTemporary | windowIgnoresMouseClicks | windowIgnoresKeyPresses);
        }
#endif
    }
    void *getNativeHandle() const override {
#if JUCE_LINUX || JUCE_BSD
        if (const auto *peer = cursorTarget ? cursorTarget->getPeer() : nullptr)
            return peer->getNativeHandle();
#endif
        return nullptr;
    }
    void setVisible(bool v) override { visible = v; }
    void setTitle(const juce::String &) override {}
    void setBounds(const juce::Rectangle<int> &b, bool) override { bounds = b; }
    juce::Rectangle<int> getBounds() const override { return bounds; }
    using ComponentPeer::globalToLocal;
    using ComponentPeer::localToGlobal;
    juce::Point<float> localToGlobal(juce::Point<float> p) override { return p; }
    juce::Point<float> globalToLocal(juce::Point<float> p) override { return p; }
    void setMinimised(bool) override {}
    bool isMinimised() const override { return false; }
    bool isShowing() const override { return visible; }
    void setFullScreen(bool) override {}
    bool isFullScreen() const override { return false; }
    void setIcon(const juce::Image &) override {}
    bool contains(juce::Point<int> p, bool) const override {
        return bounds.withPosition(0, 0).contains(p);
    }
    OptionalBorderSize getFrameSizeIfPresent() const override {
        return OptionalBorderSize(juce::BorderSize<int>{});
    }
    juce::BorderSize<int> getFrameSize() const override { return {}; }
    bool setAlwaysOnTop(bool) override { return false; }
    void toFront(bool) override {}
    void toBehind(juce::ComponentPeer *) override {}
    bool isFocused() const override { return true; }
    void grabFocus() override {}
    void repaint(const juce::Rectangle<int> &area) override {
        ++repaints;
        if (dirty.size() < 256)
            dirty.push_back(area);
        else
            dirty.back() = dirty.back().getUnion(area);
    }
    std::vector<juce::Rectangle<int>> takeDirty() { return std::exchange(dirty, {}); }
    void performAnyPendingRepaintsNow() override {}
    void setAlpha(float) override {}
    juce::StringArray getAvailableRenderingEngines() override { return {"software"}; }
    void textInputRequired(juce::Point<int>, juce::TextInputTarget &) override {}
    unsigned repaints = 0;

  private:
    std::vector<juce::Rectangle<int>> dirty;
    juce::Rectangle<int> bounds;
    bool visible = true;
#if JUCE_LINUX || JUCE_BSD
    std::unique_ptr<juce::Component> cursorTarget;
#endif
};
class UiHeadlessRoot final : public juce::Component {
  public:
#if JUCE_VERSION >= 0x090005
    juce::ComponentPeer *createNewPeer(const juce::DesktopWindowOptions &) override { return new UiHeadlessPeer(*this); }
#else
    juce::ComponentPeer *createNewPeer(int, void *) override { return new UiHeadlessPeer(*this); }
#endif
};
} // namespace adi::ui
