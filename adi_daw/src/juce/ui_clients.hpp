// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "app_control.hpp"
#include <juce_gui_basics/juce_gui_basics.h>

namespace adi::ui {
class ClientsPage final : public juce::Component, private juce::Timer {
  public:
    explicit ClientsPage(std::function<control::AppControl *()>);
    void resized() override;

  private:
    void timerCallback() override;
    void refresh();
    void selectClient();
    void answer(bool allow);
    void say(const juce::String &);
    std::optional<control::LoopbackListener::SessionId> selectedClient() const;

    std::function<control::AppControl *()> host_;
    std::vector<control::AppControlClient> connected_;
    std::vector<control::ConsentRequest> questions_;
    bool revealed_ = false, listenerOn_ = false;

    juce::Label connection_, token_, feedback_, requestSummary_;
    juce::TextButton show_{"Show"}, copy_{"Copy pairing token"}, rotate_{"Rotate token"};
    juce::ComboBox clients_, grant_, term_;
    juce::TextButton revoke_{"Revoke"}, disconnect_{"Disconnect"}, allow_{"Allow"}, deny_{"Deny"};
    juce::TextEditor disclosure_, refusals_;
};
} // namespace adi::ui
