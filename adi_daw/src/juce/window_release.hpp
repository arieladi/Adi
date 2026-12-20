// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <memory>
#include <utility>

namespace adi::ui {
// Destroys a window that owns the component `root` points at, clearing `root` first (walk-A A27).
// Destroying a JUCE window can run the message loop: on Windows its accessibility teardown
// (UiaDisconnectAllProviders, with a UI Automation client attached) waits in a COM modal loop that
// dispatches timers and posted callbacks. One that reads `root` then must find it null, never the
// component being destroyed.
template <class Window, class Root>
void releaseWindow(std::unique_ptr<Window> &window, Root *&root) noexcept {
    root = nullptr;
    window.reset();
}

// DF-W54: a modal completion can arrive after the prompt or its project window was deleted.
template <class Reply>
auto documentPromptReply(juce::Component *root, juce::AlertWindow *prompt, Reply reply) {
    return [owner = juce::Component::SafePointer<juce::Component>(root),
            dialog = juce::Component::SafePointer<juce::AlertWindow>(prompt),
            answer = std::move(reply)](int chosen) {
        if (owner && dialog)
            answer(*dialog.getComponent(), chosen);
    };
}
} // namespace adi::ui
