// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_mix_meter.hpp"
#include "ui_look.hpp"
#include <cmath>

namespace adi::ui {
namespace {
using Reading = dsp::StereoEnvelopeMeter::Reading;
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
                const char *right, std::optional<double> value, design::Palette colours) {
    auto labels = row.removeFromTop(12);
    text(g, labels, title, juce::Colour(colours.text));
    text(g, labels, left, juce::Colour(colours.text).withAlpha(.76f), juce::Justification::centredLeft);
    text(g, labels, right, juce::Colour(colours.text).withAlpha(.76f), juce::Justification::centredRight);
    auto line = row.withSizeKeepingCentre(row.getWidth(), 3);
    g.setColour(juce::Colour(colours.ctl));
    g.fillRect(line);
    g.setColour(juce::Colour(colours.text).withAlpha(.76f));
    g.fillRect(line.getCentreX(), line.getY() - 1, 1, 5);
    if (value) {
        const auto x = line.getX() + juce::roundToInt(static_cast<double>(line.getWidth() - 1) *
                                                      (.5 + .5 * std::clamp(*value, -1., 1.)));
        g.setColour(juce::Colour(colours.acc));
        g.fillRect(x - 1, line.getY() - 2, 3, 7);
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
    scaleBox.setTitle("Meter scale");
    scaleBox.addItemList({"dBFS", "K-12", "K-14", "K-20"}, 1);
    scaleBox.setSelectedId(1, juce::dontSendNotification);
    scaleBox.onChange = [this] { display.repaint(); };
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
void MixOutputMeter::setAppearance(design::Appearance next) {
    if (appearance_ == next) return;
    const bool layoutChanged = next.density != appearance_.density;
    appearance_ = next;
    if (layoutChanged) resized();
    repaint();
    display.repaint();
}
void MixOutputMeter::resized() {
    auto area = getLocalBounds().reduced(4);
    const auto controlHeight = design::metrics(appearance_.density).pillHeight + 3;
    listenBox.setBounds(area.removeFromBottom(std::min(controlHeight, area.getHeight() / 5)).reduced(1, 0));
    auto choices = area.removeFromBottom(std::min(controlHeight, area.getHeight() / 4));
    scaleBox.setBounds(choices.removeFromLeft(choices.getWidth() / 2).reduced(1, 0));
    channelBox.setBounds(choices.reduced(1, 0));
    auto controls = area.removeFromBottom(std::min(controlHeight, area.getHeight() / 4));
    floatButton.setBounds(controls.removeFromLeft(controls.getWidth() / 2));
    resetButton.setBounds(controls.reduced(1, 0));
    display.setBounds(area);
}
void MixOutputMeter::paint(juce::Graphics &g) {
    g.fillAll(juce::Colour(design::palette(appearance_.theme).panel));
}
void MixOutputMeter::paintReadings(juce::Graphics &g) {
    const auto colours = design::palette(appearance_.theme);
    const auto metrics = design::metrics(appearance_.density);
    g.fillAll(juce::Colour(colours.win));
    auto area = display.getLocalBounds().reduced(4);
    if (area.isEmpty())
        return;
    const auto publication = display.captureSnapshot();
    const Reading *r = publication && publication->stereoEnvelope ? &*publication->stereoEnvelope : nullptr;
    g.setFont(look::font(11.f, true));
    text(g, area.removeFromTop(18), "Main output", juce::Colour(colours.text));
    g.setFont(look::font(metrics.labelSize));
    stereoRail(g, area.removeFromTop(23), "Balance", "L", "R", r ? std::optional(r->balance) : std::nullopt, colours);
    stereoRail(g, area.removeFromTop(23), "Correlation", "-1", "+1",
               r ? std::optional(r->signCoincidence) : std::nullopt, colours);
    const auto values = [&](const char *label, double a, double b) {
        auto line = area.removeFromTop(14);
        text(g, line, label, juce::Colour(colours.text).withAlpha(.76f));
        text(g, line, r ? number(a) : "-", juce::Colour(colours.text), juce::Justification::centredLeft);
        text(g, line, r ? number(b) : "-", juce::Colour(colours.text), juce::Justification::centredRight);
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
    if (area.getHeight() < 30)
        return;
    if (main_ && area.getHeight() >= 100) {
        auto line = area.removeFromBottom(17);
        text(g, line, "TP " + number(main_->truePeakDb) + "   M " + number(main_->momentaryLufs) + " LUFS",
             juce::Colour(colours.text).withAlpha(.76f));
    }
    auto names = area.removeFromBottom(13);
    const bool ms = channelBox.getSelectedId() == 2;
    text(g, names, ms ? "MID" : "LEFT", juce::Colour(colours.text).withAlpha(.76f), juce::Justification::centredLeft);
    text(g, names, ms ? "SIDE" : "RIGHT", juce::Colour(colours.text).withAlpha(.76f), juce::Justification::centredRight);
    const int top = area.getY() + 4, height = std::max(1, area.getHeight() - 8);
    const auto yDb = [&](double value) {
        return top + juce::roundToInt(height * std::clamp(-value / 48., 0., 1.));
    };
    const auto left = area.getX() + area.getWidth() / 5, right = area.getRight() - area.getWidth() / 5;
    const int barWidth = std::clamp(area.getWidth() / 12, 4, 16);
    const int gap = std::max(3, area.getWidth() / 40);
    for (int tick = 0; tick >= -48; tick -= height > 280 ? 3 : 6) {
        const auto y = yDb(tick);
        const auto label = juce::String(tick + static_cast<int>(offset));
        text(g, {area.getX(), y - 5, left - area.getX() - 2, 10}, label, juce::Colour(colours.text).withAlpha(.76f),
             juce::Justification::centredRight);
        text(g, {right + 2, y - 5, area.getRight() - right - 2, 10}, label, juce::Colour(colours.text).withAlpha(.76f),
             juce::Justification::centredLeft);
    }
    const int amber = yDb(-9.), red = yDb(-3.);
    for (std::size_t ch = 0; ch < 2; ++ch) {
        const auto x = ch ? right - barWidth : left;
        const auto dynX = ch ? x - gap - barWidth : x + barWidth + gap;
        g.setColour(juce::Colour(colours.ctl));
        g.fillRect(x, top, barWidth, height);
        g.fillRect(dynX, top, barWidth, height);
        if (!r)
            continue;
        const auto peakY = yDb(db(r->peak[ch])), rmsY = yDb(db(r->sineReferencedRms[ch]));
        const double anchor = floatButton.getToggleState() ? db(r->floatingPeak[ch]) : 0.;
        const auto dynTop = yDb(anchor), dynBottom = yDb(anchor - r->dynamicDb[ch]);
        for (auto y = top; y < top + height; y += 4) {
            const int segment = std::min(3, top + height - y);
            if (y >= std::min(rmsY, peakY)) {
                const auto colour = y < red ? juce::Colour(0xffe47468) : y < amber ? juce::Colour(colours.acc) : juce::Colour(colours.val);
                g.setColour(y >= rmsY ? colour : colour.darker(.62f));
                g.fillRect(x, y, barWidth, segment);
            }
            if (y >= dynTop && y < dynBottom) {
                g.setColour(juce::Colour(colours.acc));
                g.fillRect(dynX, y, barWidth, segment);
            }
        }
        if (r->peakHold[ch] > 0) {
            g.setColour(juce::Colour(colours.text));
            g.fillRect(x - 1, yDb(db(r->peakHold[ch])), barWidth + 2, 2);
        }
        if (r->rmsHold[ch] > 0) {
            g.setColour(juce::Colour(colours.val));
            g.fillRect(x - 1, yDb(db(r->rmsHold[ch])), barWidth + 2, 1);
        }
    }
    if (!r)
        text(g, area, display.status() == SharedSpectrumView::Status::Unavailable ? "Unavailable" : "Waiting",
             juce::Colour(colours.text));
}
} // namespace adi::ui
