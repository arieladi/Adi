// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "ui_analysis.hpp"

namespace adi::ui {
// A window-clocked passive meter of the post-fader Main signal.
class MixOutputMeter final : public juce::Component {
  public:
    MixOutputMeter();
    void frame(const std::shared_ptr<SharedAnalysis> &, std::int64_t mainTrack,
               const std::shared_ptr<const MainMeterSource> &loudness = {});
    void suspend(bool value) { display.suspend(value); }
    void resized() override;
    void paint(juce::Graphics &) override;
    SharedSpectrumView display;
    juce::ComboBox scaleBox, channelBox;
    juce::ToggleButton floatButton{"Float"};
    juce::TextButton resetButton{"Reset"};

  private:
    void paintReadings(juce::Graphics &);
    double offsetDb() const noexcept;
    std::weak_ptr<const SharedAnalysis::CaptureResult> lastPublication_;
    std::weak_ptr<const MainMeterSource> lastMainSource_;
    std::optional<MainMeterSnapshot> main_;
};
} // namespace adi::ui
