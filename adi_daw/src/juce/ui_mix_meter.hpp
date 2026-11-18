// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ui_analysis.hpp"
#include "ui_look.hpp"
#include "adi/engine/main_audition.hpp"

namespace adi::ui {
// A window-clocked passive meter of the post-fader Main signal.
class MixOutputMeter final : public juce::Component {
  public:
    MixOutputMeter();
    ~MixOutputMeter() override { stopAudition(); }
    void frame(const std::shared_ptr<SharedAnalysis> &, std::int64_t mainTrack,
               const std::shared_ptr<const MainMeterSource> &loudness = {});
    void suspend(bool value);
    void visibilityChanged() override;
    // Ends an active listen synchronously when the containing window is hidden.
    void stopAudition();
    void setAuditionSink(std::function<void(engine::MainAudition)> sink);
    juce::ComboBox listenBox;
    void setAppearance(look::Appearance);
    void resized() override;
    void paint(juce::Graphics &) override;
    SharedSpectrumView display;
    juce::ComboBox scaleBox, channelBox;
    juce::ToggleButton floatButton{"Float"};
    juce::TextButton resetButton{"Reset"};

  private:
    look::Appearance appearance_ = look::appearance();
    std::function<void(engine::MainAudition)> audition_;
    void paintReadings(juce::Graphics &);
    double offsetDb() const noexcept;
    std::weak_ptr<const SharedAnalysis::CaptureResult> lastPublication_;
    std::weak_ptr<const MainMeterSource> lastMainSource_;
    std::optional<MainMeterSnapshot> main_;
};
} // namespace adi::ui
