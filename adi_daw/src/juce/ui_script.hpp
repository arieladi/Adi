// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ui_control.hpp"
#include <fstream>
#include <map>

namespace adi::ui {
class UiScript : public std::enable_shared_from_this<UiScript> {
  public:
    using AppRequest = std::function<nlohmann::json(const std::string &, const nlohmann::json &)>;
    using Finish = std::function<void(int)>;
    UiScript(UiControl &, juce::File script, juce::File output, AppRequest, Finish);
    ~UiScript();
    void next();

  private:
    void record(nlohmann::json);
    nlohmann::json expand(const nlohmann::json &) const;
    void perform(nlohmann::json line, int attempts);
    void completed(const nlohmann::json &, nlohmann::json, const juce::Image &, int attempts);
    void advance();

    UiControl &control_;
    juce::File output_;
    AppRequest app_;
    Finish finish_;
    std::ifstream script_;
    std::ofstream transcript_;
    std::map<std::string, nlohmann::json> replies_;
    unsigned lineNumber_ = 0;
    bool failed_ = false;
};
} // namespace adi::ui
