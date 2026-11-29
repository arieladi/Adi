// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <nlohmann/json_fwd.hpp>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace adi::ui {
class AdiRootComponent;

// Owned by the window host. Request and destruction run on the JUCE message thread.
// A host supplies windows by id each time because input can replace or close them.
class UiControl {
  public:
    struct Window {
        std::string id;
        juce::Component *component;
        AdiRootComponent *root = nullptr;
    };
    using Windows = std::function<std::vector<Window>()>;
    using Frame = std::function<void()>;
    using Hold = std::function<void(int milliseconds)>;
    using Reply = std::function<void(nlohmann::json, juce::Image)>;
    using Wanted = std::function<bool()>;

    explicit UiControl(Windows, Frame = {}, Hold = {});
    ~UiControl();
    UiControl(const UiControl &) = delete;
    UiControl &operator=(const UiControl &) = delete;

    // One request in flight. The callback receives an "error" object on rejection.
    // A false return means the request was not queued.
    bool request(std::string method, nlohmann::json params, Reply, Wanted = {});

  private:
    struct State;
    std::shared_ptr<State> state_;
};
} // namespace adi::ui
