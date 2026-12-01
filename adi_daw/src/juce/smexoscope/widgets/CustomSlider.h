#pragma once

#include "../../ui_controls.hpp"

class CustomSlider : public adi::ui::ValueSlider
{
public:
    CustomSlider(const juce::Image& handleImage);

    void paint(juce::Graphics& g) override;

private:
    juce::Image handleImage;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CustomSlider)
};
