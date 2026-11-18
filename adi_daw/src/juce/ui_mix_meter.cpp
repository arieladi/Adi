// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_mix_meter.hpp"
#include "ui_look.hpp"
#include <cmath>

namespace adi::ui {
namespace {
using Reading = dsp::StereoEnvelopeMeter::Reading;
using Weighting = dsp::StereoEnvelopeMeter::Weighting;
double db(double amplitude) {
    return amplitude > 0. ? 20. * std::log10(amplitude) : -std::numeric_limits<double>::infinity();
}
juce::String number(double value) {
    return std::isfinite(value) ? juce::String(value, 1) : juce::String("-inf");
}
void text(juce::Graphics &g, juce::Rectangle<int> area, const juce::String &value, juce::Colour color,
          juce::Justification alignment = juce::Justification::centred) {
    g.setColour(color);
    g.drawFittedText(value, area, alignment, 1);
}
void stereoRail(juce::Graphics &g, juce::Rectangle<int> row, const char *title, const char *left,
                const char *right, std::optional<double> value) {
    auto labels = row.removeFromTop(look::mixMeterRailLabelHeight);
    text(g, labels, title, look::text);
    text(g, labels, left, look::textDim, juce::Justification::centredLeft);
    text(g, labels, right, look::textDim, juce::Justification::centredRight);
    const int hairline = juce::roundToInt(look::hairline);
    const int markerInset = juce::roundToInt(look::radiusSmall);
    const auto line = row.withSizeKeepingCentre(row.getWidth(), juce::roundToInt(look::radiusThumb));
    g.setColour(look::chooser);
    g.fillRect(line);
    g.setColour(look::textDim);
    g.fillRect(line.getCentreX(), line.getY() - hairline, hairline, line.getHeight() + 2 * hairline);
    if (value) {
        const auto x = line.getX() + juce::roundToInt(static_cast<double>(line.getWidth() - 1) *
                                                      (.5 + .5 * std::clamp(*value, -1., 1.)));
        g.setColour(look::value);
        g.fillRect(x - hairline, line.getY() - markerInset, line.getHeight(), line.getHeight() + 2 * markerInset);
    }
}
} // namespace

MixOutputMeter::MixOutputMeter() {
    setTitle("Main output meter");
    setOpaque(true);
    display.setMode(SharedSpectrumView::Mode::StereoEnvelope);
    display.stereoDisplay = [this](juce::Graphics &g) { paintReadings(g); };
    listenBox.setTitle("Audition Main output");
    listenBox.addItemList({"Listen: Stereo", "Solo Left", "Solo Right", "Solo Mid", "Solo Side"}, 1);
    listenBox.setSelectedId(1, juce::dontSendNotification);
    listenBox.setEnabled(false);
    listenBox.onChange = [this] {
        if (audition_ && listenBox.getSelectedId() > 0)
            audition_(static_cast<engine::MainAudition>(listenBox.getSelectedId() - 1));
    };
    addAndMakeVisible(listenBox);
    scaleBox.setTitle("Meter scale and weighting");
    scaleBox.addItemList({"dBFS", "K-12", "K-14", "K-20"}, 1);
    scaleBox.addSeparator();
    scaleBox.addItemList({"Filter A", "Filter C", "Filter K"}, 5);
    scaleBox.setSelectedId(1, juce::dontSendNotification);
    scaleBox.onChange = [this] {
        static constexpr std::array weights{Weighting::A, Weighting::C, Weighting::K};
        const auto index = static_cast<unsigned>(scaleBox.getSelectedId() - 5);
        display.setMeterWeighting(index < weights.size() ? weights[index] : Weighting::Standard);
        display.repaint();
    };
    channelBox.setTitle("Meter channels");
    channelBox.addItemList({"Stereo", "M/S"}, 1);
    channelBox.setSelectedId(1, juce::dontSendNotification);
    channelBox.onChange = [this] { display.setMidSideMeter(channelBox.getSelectedId() == 2); };
    floatButton.setTitle("Floating dynamic range bars");
    floatButton.setToggleState(true, juce::dontSendNotification);
    floatButton.onClick = [this] { display.repaint(); };
    resetButton.setTitle("Reset Main meter interval");
    resetButton.onClick = [this] { display.restartMeterInterval(); };
    for (juce::Component *child :
         std::array<juce::Component *, 5>{&display, &scaleBox, &channelBox, &floatButton, &resetButton})
        addAndMakeVisible(child);
}
void MixOutputMeter::stopAudition() {
    if (listenBox.getSelectedId() == 1) return;
    listenBox.setSelectedId(1, juce::dontSendNotification);
    if (audition_) audition_(engine::MainAudition::Stereo);
}
void MixOutputMeter::setAuditionSink(std::function<void(engine::MainAudition)> sink) {
    stopAudition();
    audition_ = std::move(sink);
    listenBox.setEnabled(static_cast<bool>(audition_));
}
void MixOutputMeter::visibilityChanged() {
    if (!isShowing()) stopAudition();
}
void MixOutputMeter::suspend(bool value) {
    if (value) stopAudition();
    display.suspend(value);
}
double MixOutputMeter::offsetDb() const noexcept {
    switch (scaleBox.getSelectedId()) {
    case 2:
        return 12.;
    case 3:
        return 14.;
    case 4:
        return 20.;
    default:
        return 0.;
    }
}
void MixOutputMeter::frame(const std::shared_ptr<SharedAnalysis> &broker, std::int64_t track,
                           const std::shared_ptr<const MainMeterSource> &source) {
    display.present(broker, track);
    display.frame();
    const auto publication = display.captureSnapshot();
    const bool samePublication =
        !lastPublication_.owner_before(publication) && !publication.owner_before(lastPublication_);
    const bool sameService = !lastMainSource_.owner_before(source) && !source.owner_before(lastMainSource_);
    if (samePublication && sameService)
        return;
    lastPublication_ = publication;
    lastMainSource_ = source;
    std::optional<MainMeterSnapshot> next;
    if (publication && source && source->track == track && source->read) {
        try {
            next = source->read();
        } catch (...) {
            next.reset();
        }
        if (next && (next->track != track || next->sampleRate != publication->sampleRate ||
                     !next->formatSequence || std::isnan(next->truePeakDb) || std::isnan(next->momentaryLufs)))
            next.reset();
    }
    if (main_ != next) {
        main_ = next;
        display.repaint();
    }
}
void MixOutputMeter::setAppearance(look::Appearance next) {
    if (appearance_ == next) return;
    const bool layoutChanged = next.density != appearance_.density;
    appearance_ = next;
    if (layoutChanged) resized();
    repaint();
    display.repaint();
}
void MixOutputMeter::resized() {
    auto area = getLocalBounds().reduced(look::border);
    const int hairline = juce::roundToInt(look::hairline);
    const int controlHeight = look::mixMeterControlHeight;
    listenBox.setBounds(area.removeFromBottom(std::min(controlHeight, area.getHeight() / 5)).reduced(hairline, 0));
    auto choices = area.removeFromBottom(std::min(controlHeight, area.getHeight() / 4));
    scaleBox.setBounds(choices.removeFromLeft(choices.getWidth() / 2).reduced(hairline, 0));
    channelBox.setBounds(choices.reduced(hairline, 0));
    auto controls = area.removeFromBottom(std::min(controlHeight, area.getHeight() / 4));
    floatButton.setBounds(controls.removeFromLeft(controls.getWidth() / 2));
    resetButton.setBounds(controls.reduced(hairline, 0));
    display.setBounds(area);
}
void MixOutputMeter::paint(juce::Graphics &g) {
    g.fillAll(look::panel);
}
void MixOutputMeter::paintReadings(juce::Graphics &g) {
    g.fillAll(look::frame);
    auto area = display.getLocalBounds().reduced(look::border);
    if (area.isEmpty())
        return;
    const auto publication = display.captureSnapshot();
    const Reading *r = publication && publication->stereoEnvelope ? &*publication->stereoEnvelope : nullptr;
    g.setFont(look::font(look::fontLabel, true));
    text(g, area.removeFromTop(look::mixMeterTitleHeight), "Main output", look::text);
    g.setFont(look::font(look::fontTiny));
    stereoRail(g, area.removeFromTop(look::mixMeterRailHeight), "Balance", "L", "R", r ? std::optional(r->balance) : std::nullopt);
    stereoRail(g, area.removeFromTop(look::mixMeterRailHeight), "Correlation", "-1", "+1",
               r ? std::optional(r->signCoincidence) : std::nullopt);
    const auto values = [&](const char *label, double a, double b) {
        auto line = area.removeFromTop(look::mixMeterReadingHeight);
        text(g, line, label, look::textDim);
        text(g, line, r ? number(a) : "-", look::text, juce::Justification::centredLeft);
        text(g, line, r ? number(b) : "-", look::text, juce::Justification::centredRight);
    };
    const auto offset = offsetDb();
    if (r) {
        values("Peak", db(r->maximumPeak[0]) + offset, db(r->maximumPeak[1]) + offset);
        values("Dynamic", r->dynamicDb[0], r->dynamicDb[1]);
        values("RMS", db(r->sineReferencedRms[0]) + offset, db(r->sineReferencedRms[1]) + offset);
    } else {
        values("Peak", 0, 0);
        values("Dynamic", 0, 0);
        values("RMS", 0, 0);
    }
    if (area.getHeight() < look::mixMeterMinimumBarHeight)
        return;
    if (main_ && area.getHeight() >= look::mixMeterLoudnessMinimumHeight) {
        auto line = area.removeFromBottom(look::fieldHeight);
        text(g, line, "TP " + number(main_->truePeakDb) + "   M " + number(main_->momentaryLufs) + " LUFS",
             look::textDim);
    }
    auto names = area.removeFromBottom(look::mixMeterChannelLabelHeight);
    const bool ms = channelBox.getSelectedId() == 2;
    text(g, names, ms ? "MID" : "LEFT", look::textDim, juce::Justification::centredLeft);
    text(g, names, ms ? "SIDE" : "RIGHT", look::textDim, juce::Justification::centredRight);
    const int hairline = juce::roundToInt(look::hairline);
    const int heavyLine = juce::roundToInt(look::heavyLine);
    const int top = area.getY() + look::border, height = std::max(hairline, area.getHeight() - 2 * look::border);
    const auto yDb = [&](double value) {
        return top + juce::roundToInt(height * std::clamp(-value / 48., 0., 1.));
    };
    const auto left = area.getX() + area.getWidth() / 5, right = area.getRight() - area.getWidth() / 5;
    const int barWidth = std::clamp(area.getWidth() / 12, look::border, look::mixMeterMaxBarWidth);
    const int gap = std::max(juce::roundToInt(look::radiusThumb), area.getWidth() / 40);
    const int labelHeight = juce::roundToInt(look::fontSmall);
    for (int tick = 0; tick >= -48; tick -= height > look::mixMeterDenseScaleHeight ? 3 : 6) {
        const auto y = yDb(tick);
        const auto label = juce::String(tick + static_cast<int>(offset));
        text(g, {area.getX(), y - labelHeight / 2, left - area.getX() - heavyLine, labelHeight}, label, look::textDim,
             juce::Justification::centredRight);
        text(g, {right + heavyLine, y - labelHeight / 2, area.getRight() - right - heavyLine, labelHeight}, label, look::textDim,
             juce::Justification::centredLeft);
    }
    const int amber = yDb(-9.), red = yDb(-3.);
    for (std::size_t ch = 0; ch < 2; ++ch) {
        const auto x = ch ? right - barWidth : left;
        const auto dynX = ch ? x - gap - barWidth : x + barWidth + gap;
        g.setColour(look::chooser);
        g.fillRect(x, top, barWidth, height);
        g.fillRect(dynX, top, barWidth, height);
        if (!r)
            continue;
        const auto peakY = yDb(db(r->peak[ch])), rmsY = yDb(db(r->sineReferencedRms[ch]));
        const double anchor = floatButton.getToggleState() ? db(r->floatingPeak[ch]) : 0.;
        const auto dynTop = yDb(anchor), dynBottom = yDb(anchor - r->dynamicDb[ch]);
        for (auto y = top; y < top + height; y += look::mixMeterSegmentHeight + hairline) {
            const int segment = std::min(look::mixMeterSegmentHeight, top + height - y);
            if (y >= std::min(rmsY, peakY)) {
                const auto colour = y < red ? look::record : y < amber ? look::handle : look::meterLevel;
                g.setColour(y >= rmsY ? colour : colour.darker());
                g.fillRect(x, y, barWidth, segment);
            }
            if (y >= dynTop && y < dynBottom) {
                g.setColour(look::value);
                g.fillRect(dynX, y, barWidth, segment);
            }
        }
        if (r->peakHold[ch] > 0) {
            g.setColour(look::meterPeak);
            g.fillRect(x - hairline, yDb(db(r->peakHold[ch])), barWidth + 2 * hairline, heavyLine);
        }
        if (r->rmsHold[ch] > 0) {
            g.setColour(look::accent);
            g.fillRect(x - hairline, yDb(db(r->rmsHold[ch])), barWidth + 2 * hairline, hairline);
        }
    }
    if (!r)
        text(g, area, display.status() == SharedSpectrumView::Status::Unavailable ? "Unavailable" : "Waiting",
             look::text);
}
} // namespace adi::ui
