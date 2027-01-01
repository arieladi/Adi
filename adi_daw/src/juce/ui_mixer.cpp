// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/engine/plan.hpp"
#include "adi/row_ids.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include "adi/drum_pad.hpp"
#include "adi/track_audio_input.hpp"
#include "adi/track_audio_output.hpp"
#include "ui_mpe_menu.hpp"
#include "ui_mixer.hpp"
#include "ui_midi_layout.hpp"
#include "adi/engine/midi_input_route.hpp"
#include "ui_controls.hpp"
#include "ui_shell.hpp"
#include "ui_automation_menu.hpp"
#include "ui_value_entry.hpp"
#include "adi/engine/midi_clips.hpp"
#include "adi/engine/mixer.hpp"
#include "adi/engine/graph.hpp"
#include "adi/ui/automation_mode.hpp"
#include "adi/ui/automation_override.hpp"
#include "adi/ui/cue_edits.hpp"
#include "adi/ui/midi_tracks.hpp"
#include "adi/ui/note_geometry.hpp"
#include <juce_audio_basics/juce_audio_basics.h>
#include "adi/ui/send_edits.hpp"
#include "adi/ui/track_edits.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <numbers>
#include <map>
#include <span>
#include <utility>
namespace adi::ui {
namespace {
// Meter timing is in seconds on the UI clock, independent of the audio block size.
constexpr double kLevelFallDbPerSecond = 20., kPeakFallDbPerSecond = 75.;
constexpr double kPeakHoldSeconds = 2., kLevelRiseSeconds = .2;
// A note shorter than a window frame still needs a visible flash.
constexpr double kMidiPulseSeconds = .125, kMidiDataSeconds = .45;
// `shown` after `seconds` of falling at the rate, never under `now`, the engine's value; silence
// once under the meter's floor.
float fallen(float shown, float now, double seconds, double dbPerSecond) noexcept {
    if (now >= shown)
        return now;
    const double db = 20 * std::log10(static_cast<double>(shown)) - dbPerSecond * seconds;
    const auto level = static_cast<float>(std::pow(10., db / 20));
    return level <= 1.e-6f ? now : std::max(now, level);
}
// Six 6 dB steps of the same height from +6 to -30. Compress the lower part of
// the existing display taper into the remaining height, keeping -60 at its foot.
constexpr double kMeterKnee = -30., kMeterKneeDepth = .66;
double stripMeterDepth(double db) noexcept {
    if (db >= kMeterKnee)
        return std::max(0., (6. - db) * kMeterKneeDepth / (6. - kMeterKnee));
    const double knee = engine::meterDepth(kMeterKnee);
    return std::lerp(kMeterKneeDepth, 1., (engine::meterDepth(db) - knee) / (1. - knee));
}
// SC-648, Live 12.4. The readings are for the volume section alone, in 18 px steps.
std::span<const int> meterNumbers(int height) noexcept {
    static constexpr int shortest[]{0, -24, -48};
    static constexpr int at89[]{0, -12, -24, -36, -60};
    static constexpr int at107[]{0, -12, -24, -36, -48};
    static constexpr int at123[]{0, -12, -24, -36, -48, -60};
    static constexpr int at125[]{0, -6, -12, -18, -24, -36, -48, -60};
    static constexpr int at143[]{0, -6, -12, -18, -24, -30, -36, -48, -60};
    static constexpr int at179[]{6, 0, -6, -12, -18, -24, -30, -36, -42, -48, -60};
    static constexpr int at215[]{6, 0, -6, -12, -18, -24, -30, -36, -42, -48, -54, -60};
    if (height >= 215) return at215;
    if (height >= 179) return at179;
    if (height >= 143) return at143;
    if (height >= 125) return at125;
    if (height >= 123) return at123;
    if (height >= 107) return at107;
    if (height >= 89) return at89;
    return shortest;
}
double stripFaderLevel(double depth) noexcept {
    if (depth <= kMeterKneeDepth)
        return 6. - depth * (6. - kMeterKnee) / kMeterKneeDepth;
    const double knee = engine::meterDepth(kMeterKnee);
    return engine::faderLevel(std::lerp(knee, 1., (depth - kMeterKneeDepth) / (1. - kMeterKneeDepth)));
}
// The Solo's half-coloured state (look::LiveLook draws it), named once.
const juce::Identifier kHalfLit{"live.half"};
const juce::Identifier kButtonLit{"adi.lit"};
const juce::var kAccentButtonLit{juce::String("accent")}, kValueButtonLit{juce::String("value")};
// Live's fader runs from -inf to +6 dB; ADI's bottom stop is -inf. What the bottom stop writes is
// silence as the format defines it, at or below -150 dB (SPEC §6.9), never the -70 dB it stands
// on: -70 dB is quiet, not silent.
constexpr double kFloorDb = engine::kFaderFloorDb, kTopDb = 6, kSilenceDb = -150;
double writtenVolume(double db) noexcept { return db <= kFloorDb ? kSilenceDb : db; }
std::optional<double> levelValue(juce::String text, double floor) {
    text = text.trim().toLowerCase();
    if (text.endsWith("db"))
        text = text.dropLastCharacters(2).trimEnd();
    if (text == "-inf" || text == "-infinity" || text == juce::String::fromUTF8("−∞"))
        return floor;
    return valueNumber(text);
}

std::optional<double> panValue(juce::String text) {
    text = text.trim().toUpperCase();
    if (text == "C")
        return 0;
    const bool left = text.endsWithChar('L'), right = text.endsWithChar('R');
    const auto parsed = valueNumber(left || right ? text.dropLastCharacters(1) : text);
    if (!parsed)
        return std::nullopt;
    return (left ? -std::abs(*parsed) : right ? std::abs(*parsed) : *parsed) / 50;
}
// One of Live's In/Out choosers: the shared chooser (language.png part D), its label and its arrow.
// A dimmed one keeps its label dim; an empty one has no arrow: the button's box alone.
void drawChooser(juce::Graphics &g, juce::Rectangle<float> r, const juce::String &label, bool enabled) {
    if (label.isEmpty()) {
        controls::button(g, r, controls::ButtonState::Rest);
        return;
    }
    controls::chooser(g, r, label, look::fontBody, enabled);
}
constexpr int kCuePairCount = engine::OutputChannelMap::maximumChannels - 1;
// Main and Cue share the same configured destinations. An open physical pair
// alone does not tell us whether its stereo or mono entries are switched on.
bool monitorAvailable(const AdiRootComponent &root, int first, bool mono,
                      const std::optional<engine::OutputChannelMap> &grant) {
    if (grant) {
        if (mono ? grant->packedMono(first) < 0 : !grant->pairConfigured(first) || grant->packedPair(first) < 0)
            return false;
    } else if (root.physicalOutputChannels) {
        return false;
    }
    const auto &configured = mono ? root.monoAudioOutputs : root.externalAudioOutputs;
    if (!configured) return grant ? mono || first % 2 == 0 : !mono && first == 0;
    const auto choices = configured();
    return std::ranges::find(choices, first, &std::pair<int, std::string>::first) != choices.end();
}
juce::String monitorName(const AdiRootComponent &root, int first, bool mono) {
    const auto &configured = mono ? root.monoAudioOutputs : root.externalAudioOutputs;
    if (configured)
        for (const auto &[channel, name] : configured())
            if (channel == first) return juce::String::fromUTF8(name.c_str());
    return mono ? juce::String(first + 1) : juce::String(first + 1) + "/" + juce::String(first + 2);
}
const juce::String &cuePairLabel(int first) {
    // The compact button uses channel numbers. Build the labels before its first frame.
    static const auto labels = [] {
        std::array<juce::String, kCuePairCount> pairs;
        for (int pair = 0; pair < kCuePairCount; ++pair) {
            const auto channel = pair + 1;
            pairs[static_cast<std::size_t>(pair)] = juce::String(channel) + "/" + juce::String(channel + 1);
        }
        return pairs;
    }();
    return labels[static_cast<std::size_t>(std::clamp(first, 0, kCuePairCount - 1))];
}
class InputMenuReading {
  public:
    explicit InputMenuReading(std::shared_ptr<ExternalInputMeter> meter) : meter_(std::move(meter)) {
        meter_->beginReading();
    }
    ~InputMenuReading() { meter_->endReading(); }
    InputMenuReading(const InputMenuReading &) = delete;
    InputMenuReading &operator=(const InputMenuReading &) = delete;

  private:
    std::shared_ptr<ExternalInputMeter> meter_;
};

class InputMenuRow final : public juce::PopupMenu::CustomComponent, private juce::Timer {
  public:
    InputMenuRow(const ExternalAudioInput &input, std::shared_ptr<ExternalInputMeter> meter, bool selected)
        : CustomComponent(true), name_(juce::String::fromUTF8(input.label.c_str())),
          channels_(input.channels), meter_(std::move(meter)), selected_(selected) {
        if (meter_)
            startTimerHz(20);
    }
    void getIdealSize(int &width, int &height) override {
        width = 224;
        height = 22;
    }
    void paint(juce::Graphics &g) override {
        if (isItemHighlighted())
            g.fillAll(look::field.brighter(0.15f));
        auto bounds = getLocalBounds().toFloat().reduced(6.f, 4.f);
        const auto mark = bounds.removeFromLeft(14.f);
        if (selected_) {
            g.setColour(look::accent);
            g.fillEllipse(juce::Rectangle<float>(5.f, 5.f).withCentre(mark.getCentre()));
        }
        if (meter_ && !channels_.empty()) {
            const auto meters = bounds.removeFromRight(54.f).reduced(3.f, 1.f);
            const auto band = meters.getHeight() / static_cast<float>(channels_.size());
            for (std::size_t index = 0; index < channels_.size(); ++index) {
                const auto lane = meters.withY(meters.getY() + static_cast<float>(index) * band)
                                          .withHeight(band - 1.f);
                const auto peak = meter_->peak(channels_[index]);
                const auto db = 20. * std::log10(static_cast<double>(std::max(1.e-6f, peak)));
                const auto fill = static_cast<float>(std::clamp(1. - meterDepth(db), 0., 1.));
                g.setColour(look::display);
                g.fillRect(lane);
                g.setColour(peak >= 1.f ? look::record : look::meterLevel);
                g.fillRect(lane.withWidth(lane.getWidth() * fill));
            }
        }
        g.setColour(look::text);
        g.setFont(look::font(look::fontBody));
        g.drawText(name_, bounds, juce::Justification::centredLeft);
    }

  private:
    void timerCallback() override {
        if (isShowing())
            repaint();
    }
    juce::String name_;
    std::vector<std::uint32_t> channels_;
    std::shared_ptr<ExternalInputMeter> meter_;
    bool selected_;
};

// Live's monitoring switch: In, Auto and Off, one of three (language.png part D) across the span its
// three boxes took (16, 23 and 19 wide, `gap` apart), the track's choice lit (MX-09).
const juce::StringArray &monitorLabels() {
    static const juce::StringArray labels{"In", "Auto", "Off"};
    return labels;
}
juce::Rectangle<int> monitorBox(int x, int y, int gap) noexcept {
    return {x, y, 16 + 23 + 19 + 2 * gap, 13};
}
int monitorIndex(Monitor m) noexcept { return m == Monitor::In ? 0 : m == Monitor::Auto ? 1 : 2; }
// The choice whose cell holds `at`, if any.
std::optional<Monitor> monitorCellAt(juce::Rectangle<float> box, juce::Point<int> at) {
    if (!box.contains(at.toFloat()))
        return std::nullopt;
    for (int i = 0; i < 3; ++i)
        if (controls::oneOfCell(box, monitorLabels(), i).contains(at.toFloat()))
            return i == 0 ? Monitor::In : i == 1 ? Monitor::Auto : Monitor::Off;
    return std::nullopt;
}
bool deleteEnvelopeKey(const juce::KeyPress &key) {
    return key.getKeyCode() == juce::KeyPress::deleteKey &&
           key.getModifiers().withoutMouseButtons() == juce::ModifierKeys::ctrlModifier;
}
void configureMixValues(ValueSlider &volume, ValueSlider &pan, bool vertical) {
    if (vertical) {
        // Live's Mixer View: the fader is the ◁ beside the meter, on the meter's scale.
        volume.setSliderStyle(juce::Slider::LinearVertical);
        volume.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        volume.getProperties().set("live.meterFader", true);
        volume.getProperties().set("live.faderX", 15);
        volume.getProperties().set("live.faderReach", MixerStrip::kFaderReach);
        volume.setColour(juce::Slider::textBoxTextColourId, look::text);
        pan.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        pan.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    } else {
        // Live's value boxes: the number in the box, the volume's filled in blue. Dragged up or down, as
        // Live's value fields are (manual 6.3, 7.1): JUCE's vertical bar, filled across all the same (LiveLook).
        for (auto *s : {&volume, &pan}) {
            s->setSliderStyle(juce::Slider::LinearBarVertical);
            s->setTextBoxStyle(juce::Slider::TextBoxLeft, false, 0, 0);
            s->setSliderSnapsToMousePosition(false);
            s->setColour(juce::Slider::textBoxTextColourId, look::text);
        }
    }
    pan.getProperties().set("live.bipolar", true);
    // A fader drag moves from where it is, not to where it was clicked: a click alone changes nothing.
    volume.setSliderSnapsToMousePosition(false);
    if (vertical)
        volume.setNormalisableRange(juce::NormalisableRange<double>(
            kFloorDb, kTopDb,
            // The foot is the floor itself, so the fader reaches silence and -70 maps back to the foot.
            [](double, double, double proportion) { return stripFaderLevel(1 - proportion); },
            [](double, double, double db) { return 1 - stripMeterDepth(db); }));
    else {
        setSliderRange(volume, kFloorDb, kTopDb, .01);
        // Live's 0 dB sits at 83 % of the box, not at the linear 92 %.
        volume.setSkewFactor(2.27);
    }
    volume.textFromValueFunction = [](double v) {
        if (v <= kFloorDb)
            return juce::String("-inf");
        return std::abs(v - std::round(v)) < .005 ? juce::String(static_cast<int>(std::lround(v)))
                                                  : juce::String(v, 1);
    };
    volume.updateText();
    volume.setTitle("Track Volume");
    volume.setTooltip("Adjusts the track's output level.");
    volume.valueFromTextFunction = [&volume](const juce::String &text) {
        return levelValue(text, kFloorDb).value_or(volume.getValue());
    };
    volume.enableValueEdits(0, .1);
    // A drag uses the displayed pan divisions; keyboard steps have their own resolution.
    pan.setNormalisableRange(juce::NormalisableRange<double>(
        -1., 1., {}, {}, [&pan](double low, double high, double value) {
            if (pan.isValueDragging())
                value = std::floor(value * 50. + .5) / 50.;
            return std::clamp(value, low, high);
        }));
    // Live's pan reads 50L to 50R, C in the middle.
    pan.textFromValueFunction = [](double v) {
        const auto n = static_cast<int>(std::lround(std::abs(v) * 50));
        return n == 0 ? juce::String("C") : juce::String(n) + (v < 0 ? "L" : "R");
    };
    pan.updateText();
    pan.setTitle("Track Panning");
    pan.setTooltip("Places the track in the stereo field. Right-click for the pan mode.");
    pan.valueFromTextFunction = [&pan](const juce::String &text) {
        if (const auto parsed = panValue(text))
            return std::floor(*parsed * 50. + .5) / 50.;
        return pan.getValue();
    };
    pan.enableValueEdits(0, 1. / 63.);
    for (auto *s : {&volume, &pan}) {
        // The wheel only scrolls, as Live (lookfeel.wheelChangesParameters).
        s->setScrollWheelEnabled(false);
    }
}
void configureRackFold(juce::TextButton &fold) {
    fold.setTitle("Show Rack Chains");
    fold.setTooltip("Show or hide rack chains in the mixer.");
    fold.setMouseClickGrabsKeyboardFocus(false);
    fold.getProperties().set("live.small", true);
    fold.setBounds(1, 1, 15, 15);
}
void showRackFold(juce::TextButton &fold, bool available, bool expanded) {
    fold.setVisible(available);
    fold.setToggleState(expanded, juce::dontSendNotification);
    const auto *symbol = expanded ? "-" : "+";
    if (fold.getButtonText() != symbol)
        fold.setButtonText(symbol);
}
} // namespace
PeakHold::PeakHold() : juce::Button("Peak Level") {
    setTitle("Peak Level");
    setTooltip("The highest peak since playback started or you last clicked here. Click to reset it.");
    onClick = [this] {
        held = 0;
        repaint();
    };
}
void PeakHold::paintButton(juce::Graphics &g, bool over, bool down) {
    const auto box = getLocalBounds().toFloat();
    const auto value = held <= 1.e-6f ? juce::String("-Inf") : juce::String(20 * std::log10(held), 1);
    const bool overload = held > 1.f;
    controls::button(g, box, controls::stateOf(false, over, down, isEnabled()), overload ? juce::String{} : value);
    if (overload) {
        g.setColour(look::lock);
        g.setFont(look::font(look::fontBody, true));
        g.drawText(value, box.reduced(2.f, 0.f), juce::Justification::centred, false);
    }
}
MixerStrip::MixerStrip(MixerPanel &panel) : cueOut(cuePairLabel(0)), panel_(panel) {
    // Focus is explicit for the channel's title menu and for Esc during a live drag (MX-23).
    setWantsKeyboardFocus(true);
    setMouseClickGrabsKeyboardFocus(false);
    addChildComponent(monitor_);
    addChildComponent(configureLayout_);
    configureLayout_.setTitle("Configure MIDI Layout");
    configureLayout_.setTooltip("Configure MIDI Layout");
    configureLayout_.onClick = [this] { configureLayout(); };
    if (!panel.vertical()) {
        // Button help is read on demand. A port can change its name between project edits,
        // and the display frame must not allocate strings.
        inputType_.currentHelp = [this] {
            return midi_ ? midiInputLabel(RoutingChooser::MidiFrom) : audioInputSourceLabel();
        };
        inputChannel_.currentHelp = [this]() -> juce::String {
            if (midi_) return midiInputLabel(RoutingChooser::MidiChannel);
            if (const auto input = trackAudioInput()) return inputTapLabel(*input);
            return audioInputIsResampling() ? "Stereo" : audioInputLabel();
        };
        outputType_.currentHelp = [this] { return outputLabel(); };
        outputChannel_.currentHelp = [this] { return outputChannel().first; };
        for (auto *button : {&inputType_, &inputChannel_, &outputType_, &outputChannel_}) {
            addChildComponent(button);
            button->onClick = [this, button] { openRoutingAt(button->getBounds().getCentre()); };
        }
    }
    if (panel.vertical()) {
        configureRackFold(rackFold_);
        addChildComponent(rackFold_);
        rackFold_.onClick = [this] { panel_.toggleRack(track_, 0); };
        addAndMakeVisible(peakHold);
        // A click resets the track's hold, not only this strip's.
        peakHold.onClick = [this] {
            peakHold.held = 0;
            // An unread peak from before the click must not refill the display.
            // The channel peaks stay for the moving meters.
            if (meter_)
                (void)meter_->takePeak();
            if (const auto at = panel_.peakLevels.find(track_); at != panel_.peakLevels.end())
                at->second = 0;
            panel_.root.arrangement.geometry.selection.clearMaterial();
            selectTitle(track_);
            panel_.root.publishSelection(AdiRootComponent::SelectionOrigin::Mixer);
            panel_.root.arrangement.changed();
            peakHold.repaint();
        };
        active.getProperties().set("live.font", static_cast<double>(look::fontTitle)); // Live's big number in its mixer
    }
    configureMixValues(volume, pan, panel.vertical());
    volume.beforeValueKey = [this](const juce::KeyPress &key) {
        if (!deleteEnvelopeKey(key))
            return false;
        panel_.root.deleteControlAutomation(volumeTarget(track_));
        return true;
    };
    pan.beforeValueKey = [this](const juce::KeyPress &key) {
        if (!deleteEnvelopeKey(key))
            return false;
        panel_.root.deleteControlAutomation(panTarget(track_));
        return true;
    };
    for (auto *s : {&volume, &pan}) {
        addAndMakeVisible(*s);
        s->applyInputSettings(panel_.root.commandSettings());
    }
    // A drag is heard while it moves and is one undo step when the mouse lets go (MX-23, SRF-02): the
    // document's live gesture, the selected tracks together when this one is among them. Typed and
    // double-click changes commit at once. Without the live gesture (outside the application) the drag
    // commits on release, as before.
    volume.onDragStart = [this] {
        dragging_ = true;
        if (!volume.isDiscreteEdit()) {
            focusIfShowing(*this);
            beginLive(volume, gesture::ScalarKind::TrackVolume, track_, {kFloorDb, kTopDb, kSilenceDb},
                      "Change \"Track Volume\"");
        }
    };
    pan.onDragStart = [this] {
        dragging_ = true;
        if (!pan.isDiscreteEdit()) {
            focusIfShowing(*this);
            beginLive(pan, gesture::ScalarKind::TrackPan, track_, {-1, 1, std::nullopt}, "Change \"Track Panning\"");
        }
    };
    volume.onDragEnd = [this] {
        dragging_ = false;
        if (!volume.isCancellingDrag() && (volume.isDiscreteEdit() || !endLive()))
            commitVolume();
    };
    pan.onDragEnd = [this] {
        dragging_ = false;
        if (!pan.isCancellingDrag() && (pan.isDiscreteEdit() || !endLive()))
            commitPan();
    };
    volume.onValueChange = [this] {
        if (live_ && !volume.isDiscreteEdit())
            panel_.root.mixerDrag(volume.getValue());
        else if (!dragging_)
            commitVolume();
    };
    pan.onValueChange = [this] {
        if (live_ && !pan.isDiscreteEdit())
            panel_.root.mixerDrag(pan.getValue());
        else if (!dragging_)
            commitPan();
    };
    // Live's Track Delay (manual 18.7): a value box reading the delay in ms to two places, Live's
    // "ms" box beside it (paintDelayUnit); a negative value pre-delays. Hidden until Live's Track
    // Options shows it (resized). Dragged up or down, as Live's value fields are (manual 6.3, the
    // Arrangement Position fields; 7.1, the scene fields): JUCE's vertical bar, drawn as the number
    // alone (LiveLook, `live.valueField`). Its travel is the engine's playable second either way (ADR-0172,
    // `StripNode::kMaxDelaySeconds`); Live's own range is to be measured.
    delay.setSliderStyle(juce::Slider::LinearBarVertical);
    delay.setTextBoxStyle(juce::Slider::TextBoxLeft, false, 0, 0);
    delay.setSliderSnapsToMousePosition(false);
    delay.setColour(juce::Slider::textBoxTextColourId, look::text);
    delay.getProperties().set("live.valueField", true);
    setSliderRange(delay, -1000, 1000, .01);
    delay.setMouseDragSensitivity(kDelayDragPixels);
    delay.textFromValueFunction = [this](double v) {
        const double magnitude = std::abs(v);
        const int decimals = delayInSamples() || magnitude >= 1000 ? 0 : magnitude >= 100 ? 1 : 2;
        return juce::String(v, decimals);
    };
    // Typed with or without its unit: "10", "10 ms", "-2.5ms".
    delay.valueFromTextFunction = [this](const juce::String &text) {
        auto number = text.trim();
        if (!delayInSamples() && number.endsWithIgnoreCase("ms"))
            number = number.dropLastCharacters(2);
        if (delayInSamples() && number.endsWithIgnoreCase("samples"))
            number = number.dropLastCharacters(7);
        else if (delayInSamples() && number.endsWithIgnoreCase("smp"))
            number = number.dropLastCharacters(3);
        return valueNumber(number).value_or(delay.getValue());
    };
    delay.updateText();
    keepLatency.setTitle("Keep Latency");
    keepLatency.setTooltip("Keep the monitored timing of audio takes outside loop recording when Monitor is In or Auto. "
                           "Turn off to apply the driver's latency correction.");
    keepLatency.setClickingTogglesState(false);
    keepLatency.onClick = [this] { panel_.root.setKeepMonitoringLatency(track_, !keepLatency.getToggleState()); };
    addChildComponent(keepLatency);
    delay.setTitle("Track Delay");
    setDelayTooltip("Delays the track's output by this many milliseconds; a negative value pre-delays it.");
    delay.setScrollWheelEnabled(false);
    delay.enableValueEdits(0, 1.);
    delay.applyInputSettings(panel_.root.commandSettings());
    delay.onDragStart = [this] {
        dragging_ = true;
        if (!delay.isDiscreteEdit()) focusIfShowing(*this);
    };
    delay.onDragEnd = [this] {
        dragging_ = false;
        if (!delay.isCancellingDrag()) commitDelay();
    };
    delay.onValueChange = [this] {
        if (!dragging_)
            commitDelay();
    };
    addChildComponent(delay);
    cueVolume.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    cueVolume.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    setSliderRange(cueVolume, kCueFloorDb, kCueTopDb, .01);
    cueVolume.setSkewFactor(2.27); // as the volume's: the top of the travel finer than the foot
    cueVolume.textFromValueFunction = [](double v) {
        return v <= kCueFloorDb ? juce::String("-inf") : juce::String(v, 1) + " dB";
    };
    cueVolume.setValue(0, juce::dontSendNotification);
    cueVolume.setTitle("Cue Volume");
    cueVolume.setTooltip("The level of cued tracks and the metronome at Cue Out.");
    cueVolume.setScrollWheelEnabled(false);
    cueVolume.valueFromTextFunction = [this](const juce::String &text) {
        return levelValue(text, kCueFloorDb).value_or(cueVolume.getValue());
    };
    cueVolume.enableValueEdits(0, .1);
    cueVolume.applyInputSettings(panel_.root.commandSettings());
    cueVolume.onDragStart = [this] {
        cueDragging_ = true;
        if (!cueVolume.isDiscreteEdit()) focusIfShowing(*this);
    };
    cueVolume.onDragEnd = [this] {
        cueDragging_ = false;
        if (!cueVolume.isCancellingDrag())
            panel_.root.setCueVolume(cueVolume.getValue(), cueVolume.isDiscreteEdit());
    };
    cueVolume.onValueChange = [this] {
        if (!cueDragging_)
            panel_.root.setCueVolume(cueVolume.getValue());
    };
    addChildComponent(cueVolume);
    cueOut.setTitle("Cue Out");
    cueOut.setTooltip("Chooses the output for cued tracks and the metronome.");
    cueOut.getProperties().set("live.small", true);
    cueOut.onClick = [this] { cueOutMenu(); };
    addChildComponent(cueOut);
    active.setTitle("Track Activator");
    active.setTooltip("Turns the track's output on or off.");
    active.getProperties().set(kButtonLit, kAccentButtonLit);
    solo.setTitle("Solo");
    solo.setTooltip("Solos the track.");
    arm.setTitle("Arm Recording");
    arm.setTooltip("Arms the track for recording.");
    for (juce::TextButton *b : {static_cast<juce::TextButton *>(&active), static_cast<juce::TextButton *>(&solo),
                                static_cast<juce::TextButton *>(&arm)}) {
        addAndMakeVisible(*b);
        b->setColour(juce::TextButton::buttonColourId, look::button);
        // Only the keyboard focuses a mixer switch, so a focused one is ringed (Live 12).
        b->setMouseClickGrabsKeyboardFocus(false);
        b->getProperties().set("live.focusRing", true);
    }
    // Live's switches when on: the activator orange, Solo blue, Arm red.
    solo.setColour(juce::TextButton::buttonOnColourId, look::value);
    solo.getProperties().set("adi.lit", "value");
    solo.getProperties().set(kHalfLit, false);
    arm.setColour(juce::TextButton::buttonOnColourId, look::record);
    arm.getProperties().set("adi.lit", "record");
    pan.addMouseListener(this, true);
    volume.addMouseListener(this, true); // the inline bar's value field is a child Label
    active.setClickingTogglesState(false);
    // Live's Track Activator (manual 18.1): the selected tracks together when this one is among them.
    active.onClick = [this] {
        auto &root = panel_.root;
        if (kind_ != "master")
            root.followAutomation(track_, activatorTarget(track_));
        root.activateTrack(track_);
    };
    active.onMenu = [this] {
        auto m = activatorMenuItems();
        if (m.getNumItems() > 0)
            panel_.showContextMenu(std::move(m), juce::PopupMenu::Options{}.withTargetComponent(&active));
    };
    // Live's Solo (manual 18.1): exclusive unless Ctrl/Cmd is held; the selected tracks together.
    // With Options > Cue Switches it is Live's Cue button (manual 18.6; MX-08): the track to Cue Out.
    solo.onClick = [this] {
        if (const auto current = panel_.root.current(); current && current->cue.cueMode)
            panel_.root.cueTrack(track_);
        else
            panel_.root.soloTrack(track_, juce::ModifierKeys::currentModifiers.isCommandDown());
    };
    // Its right-click menu: Solo in Place (manual 18.6).
    solo.onMenu = [this] { soloMenu().showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(&solo)); };
    // Live's Arm (manual 21.1): Exclusive Arm unless Ctrl/Cmd is held; the selected tracks together.
    arm.onClick = [this] { panel_.root.armTrack(track_, juce::ModifierKeys::currentModifiers.isCommandDown()); };
    // A return's Pre/Post (ADR-0203 d3), where a track has Arm: the return's own switch
    // (`TrackNode::returnSendTap`, #405), which every send into it follows, now and as each new one
    // connects. Shown on a return's row only.
    prePost.setTitle("Pre/Post");
    prePost.setTooltip("Whether this return's sends tap before or after their tracks' faders.");
    prePost.setClickingTogglesState(false);
    prePost.setColour(juce::TextButton::buttonColourId, look::button);
    prePost.setColour(juce::TextButton::buttonOnColourId, look::accent);
    prePost.setMouseClickGrabsKeyboardFocus(false);
    prePost.getProperties().set("live.focusRing", true);
    prePost.getProperties().set("live.font", static_cast<double>(look::fontLabel));
    prePost.onClick = [this] { throwPrePost(track_); };
    addChildComponent(prePost);
}
void ArmButton::paintButton(juce::Graphics &g, bool over, bool down) {
    getLookAndFeel().drawButtonBackground(g, *this, findColour(buttonColourId), over, down);
    // Live's Arm switch: a dark dot, light on red when armed. The ink, not the band, when unarmed: the
    // shared button's pressed fill is the band's grey.
    g.setColour(getToggleState() ? look::text : look::ink);
    g.fillEllipse(getLocalBounds().toFloat().withSizeKeepingCentre(8, 8));
}
// Like the Arrangement clip title, build this only when a reader asks.
std::unique_ptr<juce::AccessibilityHandler> MixerStrip::createAccessibilityHandler() {
    struct Handler final : juce::AccessibilityHandler {
        explicit Handler(MixerStrip &owner) : AccessibilityHandler(owner, juce::AccessibilityRole::group), strip(owner) {}
        juce::String getTitle() const override {
            const auto *trackNode = strip.panel_.root.reader().findTrack(strip.track_);
            return trackNode ? juce::String::fromUTF8(trackHeaderName(*trackNode, strip.number_).c_str()) : juce::String{};
        }
        MixerStrip &strip;
    };
    return std::make_unique<Handler>(*this);
}
void MixerStrip::bind(std::int64_t id) {
    if (track_ != id)
        for (juce::Component *control : std::initializer_list<juce::Component *>{
                 &monitor_, &inputType_, &inputChannel_, &outputType_, &outputChannel_})
            if (control->hasKeyboardFocus(false))
                control->giveAwayKeyboardFocus();
    track_ = id;
    position_ = number_ = 0;
    levels_ = {};
    lastFrame_ = -1;
    midiOnsets_ = midiData_ = 0;
    midiPulseUntil_ = midiDataUntil_ = midiFall_ = 0;
    midiVelocity_ = 0;
    midiYellow_ = false;
    // The Peak Level is the track's: what it held on the strip that showed it before, else -Inf.
    const auto held = panel_.peakLevels.find(id);
    peakHold.held = held != panel_.peakLevels.end() ? held->second : 0.f;
    peakHold.repaint();
    automation_.clear(); // the LEDs are the new track's
    frame(true);
}
void MixerStrip::resolveMeter() { meter_ = panel_.meter && track_ != 0 ? panel_.meter(track_) : nullptr; }
void MixerStrip::setDelayTooltip(const juce::String &tip) {
    // The box's value label covers the slider and keeps the tooltip it had when it was made: both get it.
    delay.setTooltip(tip);
    for (auto *c : delay.getChildren())
        if (auto *label = dynamic_cast<juce::Label *>(c))
            label->setTooltip(tip);
}
MixerPeaks MixerPeakFrame::read(MixerPeakFrame *frame, const engine::StripMeter *meter) {
    if (!meter)
        return {};
    // A strip can be rebound outside a display frame. Show its current
    // levels immediately without taking the next frame's held values.
    if (frame) {
        const auto hit = std::ranges::find(frame->readings_, meter, &Reading::meter);
        if (hit != frame->readings_.end()) return hit->peaks;
    }
    const auto peak = [frame](const auto &source) {
        const float current = source.peak.load(std::memory_order_relaxed);
        return frame ? std::max(current, source.takePeak()) : current;
    };
    MixerPeaks result;
    result.strip = peak(*meter);
    for (std::size_t i = 0; i < result.channels.size(); ++i)
        result.channels[i] = peak(meter->stereo[i]);
    if (frame)
        frame->readings_.push_back({meter, result});
    return result;
}
void MixerStrip::frame(bool changed, MixerPeakFrame *peaks) noexcept {
    const auto *t = panel_.root.reader().findTrack(track_);
    // Live makes Track Delay unavailable while Options > Delay Compensation is off (manual 18.7;
    // MX-04); its value stays as stored, and comes back with the switch.
    if (const bool compensated = panel_.root.commands().delayCompensation(); delay.isEnabled() != compensated) {
        delay.setEnabled(compensated);
        setDelayTooltip(compensated ? "Delays the track's output by this many milliseconds; a negative value pre-delays it."
                                    : "Track Delay is unavailable while Options > Delay Compensation is off.");
        repaint(); // its "ms" box and title follow
    }
    // A device put on a MIDI track or taken off it may give it an audio mixer or take it away.
    const auto devices = panel_.root.devices.publication ? panel_.root.devices.publication() : nullptr;
    bool sendsChanged = false;
    if (changed || devices.get() != devices_) {
        devices_ = devices.get();
        const juce::Component::SafePointer<MixerStrip> alive(this);
        sendsChanged = syncSends(devices.get());
        if (!alive) return;
    }
    const bool syncControls = changed || sendsChanged;
    if (changed) {
        // The Track Activator shows the track's number, its place in the arrangement's order,
        // as Live's (and as a # in its name does); the text changes only when it moves.
        const auto rows = panel_.root.arrangement.geometry.rows(panel_.root.reader());
        if (const auto at = rows.find(track_); at < rows.size()) {
            position_ = at + 1;
            number_ = rows[at].number();
            // A return's activator shows its letter, as Live's ("A", "B"); a track's its number. The
            // text changes only when the label does, so a steady frame allocates nothing.
            // A group's return is lettered with the group's initial first ("DA"; ADR-0247 d2), coded
            // here as a negative number so a steady frame compares and allocates nothing.
            std::array<char, 2> letter{};
            const auto letters = kind_ == "return" ? returnLetter(panel_.root.reader().tracks(), track_, letter) : 0;
            const int label = letters > 0 ? -1 - (letter[0] * 128 + (letters > 1 ? letter[1] : 0))
                                          : static_cast<int>(number_);
            if (label != label_) {
                label_ = label;
                active.setButtonText(letters > 0 ? juce::String(letter.data(), letters) : juce::String(label));
            }
            const auto parent = rows[at].place.parent;
            const auto group = parent == 0 ? rows.size() : rows.find(parent);
            if (const auto place = group < rows.size() ? group + 1 : 0; place != group_) {
                group_ = place;
                repaint();
            }
        }
    }
    const auto custom = t ? t->customLayout : std::nullopt;
    const int edo = t ? t->layoutEdo : 0;
    if (const auto layout = t ? t->controllerLayout : std::nullopt;
        layout != controllerLayout_ || edo != layoutEdo_ || custom != customLayout_) {
        controllerLayout_ = layout;
        layoutEdo_ = edo;
        customLayout_ = custom;
        resized();
        repaint();
    }
    // The track's arm and monitoring as the session's rows hold them (MX-09): lit when they change.
    if (const auto record = panel_.root.recordState(track_); record != record_) {
        if ((record.monitor == Monitor::In) != (record_.monitor == Monitor::In)) {
            active.getProperties().set(kButtonLit, record.monitor == Monitor::In ? kValueButtonLit : kAccentButtonLit);
            active.repaint();
        }
        record_ = record;
        arm.setToggleState(record.armed, juce::dontSendNotification);
        monitor_.repaint();
    }
    // Keep the stored toggle visible while monitoring is off or the source is frozen.
    keepLatency.setEnabled(t && !t->frozen && t->frozenByGroup == 0 && record_.monitor != Monitor::Off);
    // The selected tracks' controls are lighter, as Live's, a selection across tracks lighting each.
    const bool selected = track_ != 0 && panel_.root.arrangement.geometry.inSelection(panel_.root.reader(), track_);
    if (selected != selected_) {
        selected_ = selected;
        repaint();
    }
    if (changed && kind_ == "master")
        if (const auto *snapshot = panel_.root.reader().get()) {
            if (!cueDragging_)
                cueVolume.setValue(std::max(kCueFloorDb, snapshot->cue.volumeDb), juce::dontSendNotification);
            if (!panel_.vertical() && (cueFirstChannel_ != snapshot->cue.firstOutputChannel ||
                                       cueMono_ != snapshot->cue.monoOutput)) {
                cueFirstChannel_ = snapshot->cue.firstOutputChannel;
                cueMono_ = snapshot->cue.monoOutput;
                cueOut.setButtonText(cueMono_ ? juce::String(cueFirstChannel_ + 1) : cuePairLabel(cueFirstChannel_));
            }
        }
    if (kind_ == "master") {
        const auto &root = panel_.root;
        const auto grant = root.physicalOutputChannels ? root.physicalOutputChannels() : std::nullopt;
        if (!panel_.vertical())
            cueOut.setAlpha(monitorAvailable(root, cueFirstChannel_, cueMono_, grant) ? 1.f : .45f);
        // SC-624: Output Config changes can flip a stored Main Out or Cue Out between available and
        // greyed without changing the song snapshot; hash the display state without allocating so
        // steady frames stay allocation-free and repaint only when either display changes.
        std::uint64_t hash = 14695981039346656037ULL;
        const auto mixByte = [&](std::uint8_t byte) noexcept {
            hash ^= byte;
            hash *= 1099511628211ULL;
        };
        const auto mixInt = [&](int value) noexcept {
            const auto bits = static_cast<std::uint32_t>(value);
            for (int shift = 0; shift < 32; shift += 8)
                mixByte(static_cast<std::uint8_t>((bits >> shift) & 0xffu));
        };
        const auto hashChooser = [&](RoutingChooser which) noexcept {
            const auto [first, mono] = selectedOutput(which);
            const bool avail = monitorAvailable(root, first, mono, grant);
            mixInt(first);
            mixByte(mono ? 1u : 0u);
            mixByte(avail ? 1u : 0u);
            const auto &configured = mono ? root.monoAudioOutputs : root.externalAudioOutputs;
            if (configured) {
                for (const auto &[channel, name] : configured()) {
                    if (channel == first) {
                        for (const char ch : name)
                            mixByte(static_cast<std::uint8_t>(ch));
                        break;
                    }
                }
            }
            mixByte(0xffu);
        };
        hashChooser(RoutingChooser::MainOut);
        hashChooser(RoutingChooser::CueOut);
        const auto signature = static_cast<juce::int64>(hash);
        static const juce::Identifier kMonitorDisplay("adi.monitorDisplay");
        auto &props = getProperties();
        const auto *stored = props.getVarPointer(kMonitorDisplay);
        if (stored == nullptr || !stored->isInt64() || static_cast<juce::int64>(*stored) != signature) {
            props.set(kMonitorDisplay, signature);
            repaint();
        }
    }
    if (syncControls && t && (!dragging_ || sendsChanged)) {
        // Each send at its row's level, fully down without one; an off one dimmed, and its clicks
        // go to the strip, which offers Enable Send.
        const auto &rows = panel_.root.reader().sends();
        for (std::size_t i = 0; i < sends_.size(); ++i) {
            const auto *route = findSend(rows, track_, returns_[i]);
            if (draggedSendReturn_ != returns_[i])
                sends_[i]->setValue(std::clamp(sendLevel(route), kSendFloorDb, kSendTopDb), juce::dontSendNotification);
            const bool on = adi::ui::sendOn(*t, route);
            sendOn_[i] = static_cast<char>(on ? 1 : 0);
            sends_[i]->setAlpha(on ? 1.f : .45f);
            sends_[i]->setInterceptsMouseClicks(on, false);
        }
    }
    if (syncControls && t && !dragging_) {
        volume.setValue(std::max(kFloorDb, static_cast<double>(t->volumeDb)),
                        juce::dontSendNotification);
        pan.setValue(t->pan, juce::dontSendNotification);
        // The delay as the sample grid keeps it, in ms at the project's rate (manual 18.7).
        showDelay(t->delaySamples, panel_.root.reader().sampleRate());
        keepLatency.setToggleState(t->recording.keepMonitoringLatency, juce::dontSendNotification);
        active.setToggleState(!t->muted && (kind_ != "return" || panel_.root.returnHeardDuringSolo(*t)),
                              juce::dontSendNotification);
        // Solo, or with Cue Switches the track's Cue (manual 18.6; MX-08): "C" until the window lane
        // draws Live's headphones.
        const bool cueMode = panel_.root.reader().get() && panel_.root.reader().get()->cue.cueMode;
        if (cueMode_ != cueMode) {
            cueMode_ = cueMode;
            solo.setButtonText(cueMode ? "C" : "S");
            solo.setTitle(cueMode ? "Cue" : "Solo");
            solo.setTooltip(cueMode ? "Cues the track: it plays to Cue Out, for headphones, without soloing it."
                                    : "Solos the track.");
        }
        solo.setToggleState(cueMode ? panel_.root.reader().get() && cued(*panel_.root.reader().get(), track_)
                                    : t->soloed,
                            juce::dontSendNotification);
        // A group holding a soloed track shows its Solo half coloured (Live 12 manual 18.3). The
        // property is set once at construction, so a frame only changes its value.
        // In Cue mode the button is the Cue button, and solos are not heard: no half colour from them.
        const bool half = !cueMode && kind_ == "group" && !t->soloed && holdsSoloed(panel_.root.reader().tracks(), track_);
        if (static_cast<bool>(solo.getProperties()[kHalfLit]) != half) {
            solo.getProperties().set(kHalfLit, half);
            solo.repaint();
        }
        // Pre/Post, lit while the return's sends tap after the fader: the return's own switch
        // (`TrackNode::returnSendTap`, #405), on its row and on Main's strip for each return in the
        // Mixer View.
        // Mixed, a send's own tap differing (ADR-0247 d2): a dash in an accent edge, unlit.
        const auto &reader = panel_.root.reader();
        const auto current = panel_.root.current();
        auto showPost = [&reader, &current](juce::TextButton &b, std::int64_t ret) {
            const bool mixed = current && returnTapMixed(*current, ret);
            const bool post = !mixed && !returnPre(reader.findTrack(ret));
            const char *text = mixed ? "\xe2\x80\x93" : post ? "Post" : "Pre";
            if (post != b.getToggleState() || b.getButtonText() != juce::CharPointer_UTF8(text) ||
                mixed != static_cast<bool>(b.getProperties()["live.mixed"])) {
                b.setButtonText(juce::CharPointer_UTF8(text));
                b.setToggleState(post, juce::dontSendNotification);
                b.getProperties().set("live.mixed", mixed);
                b.getProperties().set("live.returnTap", !mixed);
                b.repaint();
            }
        };
        if (kind_ == "return")
            showPost(prePost, track_);
        for (std::size_t i = 0; i < returnSwitches_.size(); ++i)
            showPost(*returnSwitches_[i], returns_[i]);
        repaint();
    }
    // An automated control follows its lane at the playhead (Live 12 manual 25.4; walk-A A13); a drag
    // overrides the lane, so the control dragged shows the hand's value.
    if (t && !dragging_)
        followAutomation(t->volumeDb, t->pan);
    // Read each channel with relaxed loads. A strip bound before the session
    // had a strip for its track finds the meter on a refresh.
    if (syncControls)
        resolveMeter();
    const double now = panel_.clock ? panel_.clock() : juce::Time::getMillisecondCounterHiRes() / 1000.;
    const bool firstFrame = lastFrame_ < 0;
    const double seconds = firstFrame ? 0 : std::max(0., now - lastFrame_);
    lastFrame_ = now;
    if (!audio_) {
        const auto notes = panel_.midiActivity ? panel_.midiActivity(track_) : engine::MidiNoteActivity{};
        if (!firstFrame && notes.onsets != midiOnsets_)
            midiPulseUntil_ = now + kMidiPulseSeconds;
        if (!firstFrame && notes.data != midiData_)
            midiDataUntil_ = now + kMidiDataSeconds;
        midiOnsets_ = notes.onsets;
        midiData_ = notes.data;
        // SC-645: the column falls immediately. Keep the peak for the held note or short flash.
        const double fall = std::clamp((midiPulseUntil_ - now) / kMidiPulseSeconds, 0., 1.);
        const int velocity = notes.held || fall > 0 ? notes.velocity : 0;
        const bool yellow = now < midiDataUntil_;
        if (velocity != midiVelocity_ || fall != midiFall_ || yellow != midiYellow_) {
            midiVelocity_ = velocity;
            midiFall_ = fall;
            midiYellow_ = yellow;
            repaint(meterArea().expanded(1));
        }
        return;
    }
    const auto reading = MixerPeakFrame::read(peaks, meter_);
    const float stripPeak = reading.strip;
    if (panel_.vertical() && stripPeak > peakHold.held) {
        peakHold.held = stripPeak;
        panel_.peakLevels[track_] = stripPeak; // a track's entry is made at its first rise only
        peakHold.repaint();
    }
    if (updateLevels(levels_, meter_, reading, now, seconds, firstFrame)) {
        repaint(panel_.vertical() ? meterArea().expanded(1)
                                  : juce::Rectangle<int>((showsInOut() ? MixerPanel::kInOutWidth : 0) + 105, 0,
                                                         10, getHeight()));
    }
}
void MixerStrip::followAutomation(double volumeDb, double panValue) {
    const auto *snapshot = panel_.root.reader().get();
    if (snapshot == nullptr)
        return;
    if (automation_.size() != 3 + sends_.size())
        automation_.assign(3 + sends_.size(), {});
    // The playhead the engine evaluates its lanes at, playing or parked (ADR-0164).
    const auto tick = panel_.root.timelineTick();
    bool relit = false;
    const auto follow = [&](juce::Slider &control, AutomationShown &shown, std::string_view kind, std::int64_t owner,
                            std::string_view param, double low, double high, double own) {
        const auto lane = followedLane(*snapshot, kind, owner, param, tick);
        const auto state = !lane.automated ? Automation::None
                           : lane.overridden ? Automation::Overridden
                                             : Automation::Followed;
        relit = relit || state != shown.state;
        shown.state = state;
        if (lane.value)
            control.setValue(std::clamp(*lane.value, low, high), juce::dontSendNotification);
        else if (shown.showing) // overridden or gone: the control's own value again
            control.setValue(own, juce::dontSendNotification);
        shown.showing = lane.value.has_value();
    };
    follow(volume, automation_[0], "track", track_, "volume", kFloorDb, kTopDb, std::max(kFloorDb, volumeDb));
    follow(pan, automation_[1], "track", track_, "pan", -1, 1, panValue);
    const auto muteLane = followedLane(*snapshot, "track", track_, "mute", tick);
    const auto activator = !muteLane.automated ? Automation::None
                         : muteLane.overridden ? Automation::Overridden
                                               : Automation::Followed;
    relit = relit || activator != automation_[2].state;
    automation_[2].state = activator;
    if (muteLane.value) {
        const auto *track = snapshot->findTrack(track_);
        const bool returnHeard = kind_ != "return" || !track || panel_.root.returnHeardDuringSolo(*track);
        active.setToggleState(*muteLane.value < 0.5 && returnHeard, juce::dontSendNotification);
    } else if (automation_[2].showing) {
        const auto *track = snapshot->findTrack(track_);
        active.setToggleState(track && !track->muted && (kind_ != "return" || panel_.root.returnHeardDuringSolo(*track)),
                              juce::dontSendNotification);
    }
    automation_[2].showing = muteLane.value.has_value();
    // A send's lane is its routing row's (`sendTarget`).
    const auto &rows = panel_.root.reader().sends();
    for (std::size_t i = 0; i < sends_.size(); ++i) {
        const auto *route = findSend(rows, track_, returns_[i]);
        follow(*sends_[i], automation_[3 + i], "routing", route != nullptr ? route->id : 0, "gain_db", kSendFloorDb,
               kSendTopDb, std::clamp(sendLevel(route), kSendFloorDb, kSendTopDb));
    }
    if (relit)
        repaint();
}
const juce::Component *MixerStrip::automatedControl(std::size_t index) const noexcept {
    if (index == 0)
        return &volume;
    if (index == 1)
        return &pan;
    if (index == 2)
        return &active;
    return index - 3 < sends_.size() ? sends_[index - 3].get() : nullptr;
}
MixerStrip::Automation MixerStrip::automation(const juce::Component &control) const noexcept {
    for (std::size_t i = 0; i < automation_.size(); ++i)
        if (automatedControl(i) == &control)
            return automation_[i].state;
    return Automation::None;
}
void MixerStrip::paintOverChildren(juce::Graphics &g) {
    for (std::size_t i = 0; i < automation_.size(); ++i) {
        const auto *control = automatedControl(i);
        if (automation_[i].state == Automation::None || control == nullptr || !control->isVisible())
            continue;
        auto origin = control->getPosition().translated(1, 1);
        if (panel_.vertical() && control == &volume) {
            // LiveLook draws the triangle from faderX to faderX + 8, centred on the current level.
            const int left = volume.getProperties()["live.faderX"];
            const auto level = juce::roundToInt(volume.getPositionOfValue(volume.getValue()));
            origin = volume.getPosition().translated(left + 8 - 3, level - 3);
        } else if (panel_.vertical() && control != &active) {
            origin = controls::rotaryMarkOrigin(control->getBounds());
        }
        controls::automationMark(g, origin, automation_[i].state == Automation::Overridden);
    }
    if (dropPreview_) {
        const auto band = panel_.rowsBand() - getY();
        const auto area = getLocalBounds().getIntersection({0, band.getStart(), getWidth(), band.getLength()});
        g.setColour(look::dropTarget);
        g.drawRect(area, 2);
    }
}
void MixerStrip::resized() {
    if (panel_.vertical()) {
        // Live 11's strip, measured: the name, then
        // the mixer: the peak level at its head; pan, the activator, Solo and Arm down
        // to its foot; the meter with the fader beside them.
        const auto sections = panel_.columnSections(getHeight());
        io_ = sections.inOut;
        delay_ = sections.trackDelay;
        impact_ = sections.impact;
        shown_ = sections.sends;
        layoutMonitor();
        // Live's figure: the box across the strip, the "ms" box at its right edge.
        delay.setVisible(delay_ > 0);
        delay.setBounds(4, mixerBottom() + 19, getWidth() - 32, 13);
        // Under it, on a track that records (Live's figure: none on a return or Main).
        keepLatency.setVisible(delay_ > 0 && kind_ != "master" && kind_ != "return" && kind_ != "group");
        keepLatency.setBounds(4, mixerBottom() + 36, getWidth() - 8, 14);
        layoutSends();
        // Live's Mixer: a return has its letter and Solo but no Arm; Main none of the three.
        active.setVisible(kind_ != "master");
        solo.setVisible(kind_ != "master");
        arm.setVisible(kind_ != "master" && kind_ != "return" && kind_ != "group");
        prePost.setVisible(false);
        // A MIDI track with no instrument has no mixer but its switches and its MIDI meter.
        volume.setVisible(audio_);
        pan.setVisible(audio_);
        peakHold.setVisible(audio_);
        const int top = mixerTop(), bottom = mixerBottom();
        peakHold.setBounds(11, top + 5, 35, 12);
        pan.setBounds(15, bottom - 91, 27, 27);
        active.setBounds(18, bottom - 59, 21, 21);
        cueVolume.setVisible(kind_ == "master");
        cueVolume.setBounds(15, bottom - 62, 27, 27);
        solo.setBounds(17, bottom - 33, 23, 12);
        arm.setBounds(17, bottom - 16, 23, 12);
        const bool tall = panel_.root.mixerViewArea().getHeight() >= MixerPanel::kVolumeFieldHeight;
        if (tall != (volume.getTextBoxPosition() == juce::Slider::TextBoxBelow))
            volume.setTextBoxStyle(tall ? juce::Slider::TextBoxBelow : juce::Slider::NoTextBox,
                                   false, tall ? 40 : 0, tall ? 15 : 0);
        // The fader's travel is the meter's height, on its scale; the control reaches past both ends by
        // kFaderReach so the ◁ is pressed wherever it is drawn, at +6 dB too (LiveLook::getSliderLayout).
        const auto meter = meterArea();
        volume.setBounds(meter.getX() - 2, meter.getY() - kFaderReach, tall ? 40 : 26,
                         meter.getHeight() + kFaderReach + (tall ? 15 : kFaderReach));
        return;
    }
    // Live's rows: 13 pt boxes on a 17 pt pitch, 3 pt from the track's top. A row
    // shows only when the track is tall enough for it.
    layoutMonitor();
    const int x = showsInOut() ? MixerPanel::kInOutWidth : 0;
    const int rows = std::max(1, (getHeight() - 1) / 17);
    const bool levels = audio_ && panel_.root.state().trackMixer;
    auto place = [rows](juce::Component &c, int row, juce::Rectangle<int> r, bool shown = true) {
        c.setVisible(shown && row < rows);
        c.setBounds(r);
    };
    const bool routing = showsInOut() && (midi_ || kind_ == "audio");
    const auto chooser = [&](PaintedButton &button, int row) {
        place(button, row, {5, 3 + 17 * row, 70, 13}, routing);
    };
    chooser(inputType_, 0);
    chooser(inputChannel_, 1);
    chooser(outputType_, controllerLayout_ ? 4 : 3);
    chooser(outputChannel_, controllerLayout_ ? 5 : 4);
    if (kind_ == "master") {
        // Live's Main row: no activator, Solo or Arm; its volume where a track has its activator.
        for (juce::Component *c : std::initializer_list<juce::Component *>{&active, &solo, &arm, &prePost})
            c->setVisible(false);
        place(volume, 0, {x + 4, 3, 45, 13}, levels);
        place(pan, 1, {x + 54, 20, 45, 13}, levels);
        // The 24-pixel Main row has room beside its volume and before the meter.
        const bool room = getWidth() >= x + MixerPanel::kControlsWidth;
        place(cueOut, 0, {x + 53, 3, 32, 13}, room);
        place(cueVolume, 0, {x + 85, 1, 19, 19}, room && levels);
    } else {
        cueOut.setVisible(false);
        cueVolume.setVisible(false);
        place(active, 0, {x + 4, 3, 45, 13});
        place(solo, 0, {x + 54, 3, 20, 13});
        // A return's Pre/Post where a track has Arm, as Live's ("A", "S", "Post").
        if (kind_ == "return") {
            arm.setVisible(false);
            place(prePost, 0, {x + 76, 3, 25, 13});
        } else if (kind_ == "group") {
            // A group records nothing, so it has no Arm (Live 12 manual 18.3, the group's strip).
            arm.setVisible(false);
            prePost.setVisible(false);
        } else {
            prePost.setVisible(false);
            place(arm, 0, {x + 78, 3, 21, 13});
        }
        place(volume, 1, {x + 4, 20, 35, 13}, levels);
        place(pan, 1, {x + 54, 20, 45, 13}, levels);
    }
    // Live's sends follow the mixer controls, three per row.
    const bool sends = showsSends();
    const int sendsStart = levels ? 2 : 1;
    for (std::size_t i = 0; i < sends_.size(); ++i) {
        const int row = sendsStart + static_cast<int>(i / 3), column = static_cast<int>(i % 3);
        place(*sends_[i], row, {x + 4 + 33 * column, 3 + 17 * row, 29, 13}, sends);
    }
    // Live's Track Delay on the row after the sends, with its "ms" box (paintDelayUnit), while the
    // track controls' Track Options shows it (the D selector).
    const int after = sendsStart + (sends ? sendRows() : 0);
    place(delay, after, {x + 4, 3 + 17 * after, 45, 13}, panel_.root.state().trackOptions);
}
juce::Rectangle<int> MixerStrip::sendBounds(std::size_t index) const noexcept {
    // Live's Mixer View sends: A on the left, B to its right and lower, C under A, each 22 pt under
    // the one before; the knobs a little larger than pan's.
    const int i = static_cast<int>(index);
    return {(i % 2 == 0) ? 10 : 51, sendsTop() + 6 + kSendPitch * i, 32, 32};
}
void MixerStrip::layoutSends() {
    const auto count = std::min(shown_, panel_.sendReturns_.size());
    const auto returns = std::span<const std::int64_t>(panel_.sendReturns_).subspan(panel_.firstSend(count), count);
    // Look up each control by return ID. A track outside the return's group leaves an empty slot,
    // and Main's Pre/Post switch lines up with that return on the strips that do have its knob.
    const auto place = [&](juce::Component &control, std::size_t index, bool prePostSwitch) {
        const auto at = std::find(returns.begin(), returns.end(), returns_[index]);
        if (at != returns.end()) {
            const auto b = sendBounds(static_cast<std::size_t>(at - returns.begin()));
            control.setBounds(prePostSwitch ? juce::Rectangle<int>(b.getX(), b.getY() + 9, 34, 14) : b);
        }
        control.setVisible(at != returns.end());
    };
    for (std::size_t i = 0; i < sends_.size(); ++i)
        place(*sends_[i], i, false);
    for (std::size_t i = 0; i < returnSwitches_.size(); ++i)
        place(*returnSwitches_[i], i, true);
}
juce::Rectangle<int> MixerStrip::sendArrowBounds(bool down) const noexcept {
    // Keep the arrows in the gutter past the right-hand knob and Main's slightly wider switch.
    return {getWidth() - 10, down ? mixerTop() - 16 : sendsTop() + 5, 8, 12};
}
juce::Rectangle<int> MixerStrip::meterArea() const noexcept {
    if (!panel_.vertical())
        return {(showsInOut() ? MixerPanel::kInOutWidth : 0) + 105, 1, 8, std::max(0, getHeight() - 4)};
    // Under a tall strip's numeric field, the meter stops short of the foot.
    const bool tall = panel_.root.mixerViewArea().getHeight() >= MixerPanel::kVolumeFieldHeight;
    return {53, mixerTop() + 6, 13, std::max(0, mixerBottom() - mixerTop() - 10 - (tall ? 15 : 0))};
}
bool MixerStrip::showsSends() const noexcept {
    return !panel_.vertical() || panel_.root.state().mixerSends;
}
bool MixerStrip::showsInOut() const noexcept {
    // Shown when the View menu's In/Out is on (§42.1) and the panel is wide enough.
    return !panel_.vertical() && panel_.root.state().inOut &&
           getWidth() >= MixerPanel::kInOutWidth + MixerPanel::kControlsWidth;
}
void MixerStrip::paint(juce::Graphics &g) {
    const auto *track = panel_.root.reader().findTrack(track_);
    if (panel_.vertical()) {
        // Live's strip: grey, lighter when its track is selected; the name in the track's
        // colour; dark rules between the parts and down the right-hand edge.
        const int w = getWidth() - 2;
        g.fillAll(selected_ ? look::laneSelectedAlt : look::panel);
        g.setColour(look::separator);
        g.fillRect(w, 0, 2, getHeight());
        g.fillRect(0, kMixerTop - 2, w, 2);
        if (io_ > 0) {
            paintMixerInOut(g);
            g.setColour(look::separator);
            g.fillRect(0, sendsTop() - 2, w, 2);
        }
        if (shown_ > 0) {
            // Live's Sends section: its title at the right, each knob lettered as its return in the
            // ring's open foot; a rule under it. A strip with neither knobs nor switches keeps the
            // section's room, untitled, so the mixers line up.
            g.fillRect(0, mixerTop() - 2, w, 2);
            g.setColour(look::text);
            g.setFont(look::font(look::fontBody));
            if (!sends_.empty() || !returnSwitches_.empty()) {
                const auto first = panel_.firstSend(shown_);
                const bool canScrollUp = first > 0, canScrollDown = first + shown_ < panel_.sendReturns_.size();
                const int gutter = canScrollUp || canScrollDown ? 8 : 0;
                g.drawText("Sends", 46, sendsTop() + 6, w - 50 - gutter, 15, juce::Justification::centredRight);
                const auto drawArrow = [&](bool down) {
                    const auto b = sendArrowBounds(down).reduced(1, 4).toFloat();
                    const float wing = down ? b.getY() : b.getBottom();
                    const float point = down ? b.getBottom() : b.getY();
                    g.drawLine(b.getX(), wing, b.getCentreX(), point, 1.f);
                    g.drawLine(b.getCentreX(), point, b.getRight(), wing, 1.f);
                };
                if (canScrollUp)
                    drawArrow(false);
                if (canScrollDown)
                    drawArrow(true);
            }
            for (std::size_t i = 0; i < sends_.size(); ++i) {
                if (!sends_[i]->isVisible())
                    continue;
                const auto b = sends_[i]->getBounds();
                g.setColour(look::text.withAlpha(sendOn_[i] != 0 ? 1.f : .45f));
                g.drawText(i < letters_.size() ? letters_[i] : juce::String(), b.getX(), b.getBottom() - 9,
                           b.getWidth(), 12, juce::Justification::centred);
            }
        }
        if (impact_ > 0) {
            const int top = getHeight() - impact_;
            g.setColour(look::separator);
            g.fillRect(0, top, w, 2);
            const auto at = panel_.impactByTrack_.find(track_);
            const int lit = at == panel_.impactByTrack_.end() ? 0 : at->second.lit;
            for (int i = 0; i < 6; ++i) {
                g.setColour(i < lit ? look::accent : look::display);
                g.fillRect((w - 70) / 2 + 12 * i, top + 7, 10, 4);
            }
        }
        if (delay_ > 0) {
            // Live's Track Delay section under the mixer (manual 18.7, its figure): a band darker
            // than the mixer above it, across every strip, a rule over it; its title, the value box
            // across the strip with the lit "ms" box at its right. The band's shade is the figure's,
            // not measured (LK-03).
            const int top = mixerBottom();
            g.setColour(look::frame);
            g.fillRect(0, top, w, delay_);
            g.setColour(look::separator);
            g.fillRect(0, top, w, 2);
            g.setColour(look::text);
            g.setFont(look::font(look::fontBody, true));
            g.drawText("Track Delay", 5, top + 4, w - 10, 13, juce::Justification::centredLeft);
            paintDelayUnit(g);
        }
        if (position_ > 0) {
            g.setColour(panel_.root.arrangement.colourFor(position_ - 1));
            g.fillRect(0, 0, w, kTitleHeight);
            // A track in a group: a band in the group's colour along its top, as Live's Session
            // View draws what a group holds (manual 18.3).
            if (group_ > 0) {
                g.setColour(panel_.root.arrangement.colourFor(group_ - 1));
                g.fillRect(0, 0, w, 3);
            }
            if (track) {
                g.setColour(look::ink);
                g.setFont(look::font(look::fontBody, true));
                const int badgeSpace = track->frozen ? 14 : 0;
                const int inset = rackFold_.isVisible() ? 18 : 4;
                controls::drawTrackTitle(g, {inset, 0, std::max(0, w - inset - 4 - badgeSpace), 17},
                                         juce::String::fromUTF8(trackHeaderName(*track, number_).c_str()),
                                         track->frozen && track->freezeStale);
                if (track->frozen)
                    controls::frozenTrackBadge(g, {static_cast<float>(w - 14), 3, 11, 11});
            }
        }
        if (audio_)
            paintMeter(g, meterArea());
        else
            paintMidiMeter(g, meterArea());
        return;
    }
    // Live's columns: grey, lighter for the selected track, a dark rule between them
    // and under the track.
    g.fillAll(selected_ ? look::laneSelectedAlt : look::panel);
    g.setColour(look::separator);
    g.fillRect(0, getHeight() - 2, getWidth(), 2);
    const int x = showsInOut() ? MixerPanel::kInOutWidth : 0;
    if (x > 0) {
        g.fillRect(0, 0, 2, getHeight());
        g.fillRect(x - 1, 0, 1, getHeight());
        paintInOut(g, 2);
    }
    if (delay.isVisible())
        paintDelayUnit(g);
    if (!panel_.root.state().trackMixer)
        return;
    const auto meter = meterArea();
    if (audio_)
        paintMeter(g, meter);
    else
        paintMidiMeter(g, meter);
    if (track && track->frozen) {
        g.setColour(look::value);
        g.fillRect(meter.getRight(), meter.getY(), 2, meter.getHeight());
    }
}
juce::Rectangle<int> MixerStrip::delayUnitBounds() const {
    return {delay.getRight() + 2, delay.getY(), 22, 13};
}
bool MixerStrip::delayInSamples() const {
    return track_ != 0 && panel_.root.mixer.sampleDelayUnits_.contains(track_);
}
void MixerStrip::showDelay(std::int64_t samples, int rate) {
    const bool inSamples = delayInSamples();
    const double limit = inSamples ? std::max(1, rate) : 1000;
    const double interval = inSamples ? 1. : .01;
    const juce::ScopedValueSetter<bool> syncing(dragging_, true);
    // A change of unit changes the range; only then is the text rewritten for an unchanged value (a
    // frame with nothing new must allocate nothing).
    const bool unitChanged = delay.getMaximum() != limit || delay.getInterval() != interval;
    if (unitChanged) {
        setSliderRange(delay, -limit, limit, interval);
        delay.setMouseDragSensitivity(inSamples ? std::max(1, rate) * 2 : kDelayDragPixels);
    }
    delay.setValue(inSamples ? static_cast<double>(samples) : trackDelayMs(samples, rate), juce::dontSendNotification);
    if (unitChanged)
        delay.updateText();
}
void MixerStrip::paintDelayUnit(juce::Graphics &g) const {
    controls::button(g, delayUnitBounds().toFloat(), delay.isEnabled() ? controls::ButtonState::On : controls::ButtonState::DisabledOn,
                     delayInSamples() ? "smp" : "ms");
}
void MixerStrip::commitDelay() {
    // From the CURRENT cell, as every action is (ADR-0201): ms into samples at the project's rate,
    // one op, one undo step. The box then shows what the sample grid kept; a refusal puts it back
    // to the track's delay and the Status Bar says why.
    const auto current = panel_.root.current();
    if (!current)
        return;
    const double ms = delayInSamples() ? trackDelayMs(std::llround(delay.getValue()), current->sampleRate) : delay.getValue();
    auto edit = setTrackDelay(current->tracks, current->sampleRate, track_, ms);
    if (!edit.refusal.empty() || edit.ops.empty()) {
        if (const auto *t = current->findTrack(track_))
            showDelay(t->delaySamples, current->sampleRate);
        if (!edit.refusal.empty())
            panel_.root.say(edit.refusal);
        return;
    }
    panel_.root.submitEdits(std::move(edit.ops));
}
void MixerStrip::paintMidiMeter(juce::Graphics &g, juce::Rectangle<int> area) const {
    // Live's MIDI meter: a column of dots down the meter's place that light while notes play.
    const float d = std::min(5.5f, static_cast<float>(area.getWidth())), pitch = d + 2.5f;
    const float x = static_cast<float>(area.getCentreX()) - d / 2;
    const int dots = static_cast<int>((static_cast<float>(area.getHeight()) + 2.5f) / pitch);
    const int peak = midiVelocity_ ? std::max(1, (midiVelocity_ * dots + 63) / 127) : 0;
    const int column = static_cast<int>(std::lround(peak * midiFall_));
    for (int i = 0; i < dots; ++i) {
        const int level = dots - i;
        const bool note = level == peak || level <= column;
        g.setColour(note ? juce::Colour(255, 156, 57) :
                    level == 1 && midiYellow_ ? juce::Colour(240, 220, 0) : look::display);
        g.fillEllipse(x, static_cast<float>(area.getY()) + static_cast<float>(i) * pitch, d, d);
    }
}
namespace {
constexpr std::array layoutLabels{"All Keys", "Black Keys Only", "White Keys Only", "Closest in Pitch to Keyboard"};
static_assert(layoutLabels.size() == kControllerLayouts.size());
constexpr auto customLabel = "Custom Controller Layout";
constexpr int configureWidth = 16;
} // namespace
void MixerStrip::paintInOut(juce::Graphics &g, int x) const {
    // The track's input and monitoring go above its output.
    const int rows = std::max(1, (getHeight() - 1) / 17);
    auto chooser = [&](int row, const juce::String &label, bool enabled) {
        if (row < rows)
            drawChooser(g, {static_cast<float>(x + 3), static_cast<float>(3 + 17 * row), 70, 13}, label, enabled);
    };
    // Main plays to the outputs, a return and a group to Main or their group; none records, so none
    // has an input or the monitoring switch, as Live's (manual 18.3: a group "cannot contain clips").
    if (kind_ == "master" || kind_ == "return" || kind_ == "group") {
        if (kind_ == "master") {
            const auto [name, enabled] = monitorOutput(RoutingChooser::MainOut);
            chooser(0, name, enabled);
        } else {
            chooser(0, outputLabel(), true);
        }
        if (!externalOutputRef().empty()) {
            const auto [name, enabled] = outputChannel();
            chooser(1, name, enabled);
        }
        return;
    }
    const bool resampling = audioInputIsResampling();
    const auto trackInput = trackAudioInput();
    const auto inputChannelLabel = trackInput ? inputTapLabel(*trackInput) :
        resampling ? "Stereo" : audioInputLabel();
    const bool audioChannelEnabled = trackInput.has_value() ||
        (!resampling && static_cast<bool>(panel_.root.externalAudioInputs));
    chooser(0, midi_ ? midiInputLabel(RoutingChooser::MidiFrom) : audioInputSourceLabel(), true);
    chooser(1, midi_ ? midiInputLabel(RoutingChooser::MidiChannel) : juce::String(inputChannelLabel),
            midi_ || audioChannelEnabled);
    if (controllerLayout_ && rows > 2)
        drawChooser(g, {static_cast<float>(x + 3), 37.f, layoutEdo_ != 0 ? 70.f - configureWidth : 70.f, 13.f},
                    customLayout_ ? customLabel : layoutLabels[static_cast<std::size_t>(*controllerLayout_)], true);
    chooser(controllerLayout_ ? 4 : 3, outputLabel(), true);
    const auto [name, enabled] = outputChannel();
    chooser(controllerLayout_ ? 5 : 4, name, enabled);
}
const char *MixerStrip::audioInputLabel() const {
    if (!panel_.root.externalAudioInputs)
        return "1/2";
    const auto *track = panel_.root.reader().findTrack(track_);
    if (track)
        if (const auto *input = resolveExternalAudioInput(panel_.root.audioInputs(), track->inputRef))
            return input->label.c_str();
    return track && track->inputRef ? "Unavailable" : "No Input";
}
bool MixerStrip::audioInputIsResampling() const {
    const auto *track = panel_.root.reader().findTrack(track_);
    return track && !track->audioInput && track->inputRef == kResamplingInput;
}
std::optional<rows::TrackAudioInput> MixerStrip::trackAudioInput() const {
    const auto *track = panel_.root.reader().findTrack(track_);
    return track ? track->audioInput : std::nullopt;
}
juce::String MixerStrip::inputTapLabel(const rows::TrackAudioInput& input) const {
    if (input.tap == engine::Tap::PluginOutput && panel_.root.instrumentOutputs)
        for (const auto& [route, port] : panel_.root.instrumentOutputs(input.sourceTrack))
            if (route == input) return juce::String::fromUTF8(port.c_str());
    return trackAudioTapLabel(input.tap);
}

juce::String MixerStrip::audioInputSourceLabel() const {
    if (const auto input = trackAudioInput())
        if (const auto *track = panel_.root.reader().findTrack(input->sourceTrack))
            return juce::String::fromUTF8(track->name.c_str());
    return audioInputIsResampling() ? "Resampling" : "Ext. In";
}
bool MixerStrip::onAudioInputChannel(juce::Point<int> at) const noexcept {
    if (panel_.vertical())
        return io_ > 0 && juce::Rectangle<int>(4, kMixerTop + 31, getWidth() - 10, 13).contains(at);
    return showsInOut() && (getHeight() - 1) / 17 > 1 && juce::Rectangle<int>(5, 20, 70, 13).contains(at);
}
bool MixerStrip::onAudioInput(juce::Point<int> at) const noexcept {
    if (kind_ != "audio")
        return false;
    const bool hasChannelChooser = trackAudioInput().has_value() ||
        (panel_.root.externalAudioInputs && !audioInputIsResampling());
    if (hasChannelChooser && onAudioInputChannel(at)) return true;
    if (panel_.vertical())
        return io_ > 0 && juce::Rectangle<int>(4, kMixerTop + 15, getWidth() - 10, 13).contains(at);
    return showsInOut() && juce::Rectangle<int>(5, 3, 70, 13).contains(at);
}
juce::PopupMenu MixerStrip::audioInputMenu(bool tapOnly) {
    juce::PopupMenu menu;
    const auto *track = panel_.root.reader().findTrack(track_);
    if (!track || track->kind != "audio")
        return menu;
    const auto safe = SafePointer<MixerStrip>(this);
    const auto taps = [&](std::int64_t source) {
        juce::PopupMenu choices;
        const auto addInput = [&](rows::TrackAudioInput input, const juce::String& label) {
            choices.addItem(label, true, track->audioInput == input, [safe, id = track_, input] {
                if (safe && safe->track_ == id) safe->panel_.root.setTrackAudioInput(id, input);
            });
        };
        for (const auto mode : {engine::Tap::PreFx, engine::Tap::PostFx, engine::Tap::PostMixer})
            addInput({source, mode}, trackAudioTapLabel(mode));
        if (panel_.root.instrumentOutputs)
            for (const auto& [input, port] : panel_.root.instrumentOutputs(source))
                addInput(input, juce::String::fromUTF8(port.c_str()));
        return choices;
    };
    if (tapOnly) return track->audioInput ? taps(track->audioInput->sourceTrack) : menu;
    const auto choices = panel_.root.audioInputs();
    const auto *selected = track->audioInput ? nullptr : resolveExternalAudioInput(choices, track->inputRef);
    for (const auto &input : choices) {
        const bool inputSelected = &input == selected;
        juce::PopupMenu::Item item(juce::String::fromUTF8(input.label.c_str()));
        item.setID(-1).setTicked(inputSelected).setAction([safe, id = track_, ref = input.ref] {
            if (safe)
                safe->panel_.root.setAudioInput(id, ref);
        });
        if (panel_.root.externalInputMeter)
            item.setCustomComponent(new InputMenuRow(input, panel_.root.externalInputMeter, inputSelected));
        menu.addItem(std::move(item));
    }
    if (choices.empty())
        menu.addItem("No enabled inputs", false, false, [] {});
    menu.addItem("Resampling", true, audioInputIsResampling(), [safe, id = track_] {
        if (safe)
            safe->panel_.root.setAudioInput(id, kResamplingInput);
    });
    const auto trackChoices = panel_.root.trackAudioInputChoices(track_);
    if (!trackChoices.empty()) {
        for (const auto &source : panel_.root.reader().tracks()) {
            if (!source || !std::ranges::binary_search(trackChoices, source->id)) continue;
            menu.addSubMenu(juce::String::fromUTF8(source->name.c_str()), taps(source->id), true, nullptr,
                            track->audioInput && track->audioInput->sourceTrack == source->id);
        }
    }
    menu.addSeparator();
    menu.addItem("Configure...", static_cast<bool>(panel_.root.openAudioSettings), false, [safe] {
        if (safe && safe->panel_.root.openAudioSettings)
            safe->panel_.root.openAudioSettings();
    });
    return menu;
}
void MixerStrip::showAudioInputMenu(bool tapOnly) {
    auto menu = audioInputMenu(tapOnly);
    if (onAudioInputMenu) {
        onAudioInputMenu(std::move(menu));
        return;
    }
    std::shared_ptr<InputMenuReading> reading;
    if (panel_.root.externalInputMeter)
        reading = std::make_shared<InputMenuReading>(panel_.root.externalInputMeter);
    menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(this).withMousePosition(),
                       [reading = std::move(reading)](int) mutable { reading.reset(); });
}
juce::Rectangle<int> MixerStrip::monitorBounds() const noexcept {
    if (kind_ != "audio" && kind_ != "midi" && kind_ != "instrument")
        return {};
    if (panel_.vertical())
        return io_ > 0 ? monitorBox(4, kMixerTop + 59, 3) : juce::Rectangle<int>{};
    const int row = controllerLayout_ ? 3 : 2;
    if (!showsInOut() || (getHeight() - 1) / 17 <= row)
        return {};
    return monitorBox(5, 3 + 17 * row, 6);
}
bool MixerStrip::openRoutingAt(juce::Point<int> point) {
    if (onAudioInput(point)) {
        showAudioInputMenu(trackAudioInput().has_value() && onAudioInputChannel(point));
        return true;
    }
    if (const auto chooser = routingChooserAt(point)) {
        showRoutingMenu(*chooser);
        return true;
    }
    return false;
}
void MixerStrip::appendArrangementStops(std::vector<juce::Component *> &stops) {
    stops.insert(stops.end(), {&inputType_, &inputChannel_, &monitor_, &outputType_, &outputChannel_,
                               &active, &solo, &arm});
    if (kind_ == "audio") {
        stops.insert(stops.end(), {&volume, &pan});
        for (const auto &send : sends_)
            stops.push_back(send.get());
    }
}
void MixerStrip::layoutMonitor() {
    const auto bounds = monitorBounds();
    monitor_.setBounds(bounds);
    monitor_.setVisible(!bounds.isEmpty());
    const bool vertical = panel_.vertical();
    configureLayout_.setBounds((vertical ? getWidth() - 6 : 75) - configureWidth,
                               vertical ? kMixerTop + 45 : 37, configureWidth, 13);
    configureLayout_.setVisible(layoutEdo_ != 0 &&
                                routingChooserAt(configureLayout_.getBounds().getCentre()) == RoutingChooser::MidiLayout);
    configureLayout_.setEnabled(customLayout_ && layoutEdo_ != 0);
}
std::optional<Monitor> MixerStrip::monitorAt(juce::Point<int> at) const noexcept {
    return monitorCellAt(monitorBounds().toFloat(), at);
}
MixerStrip::MonitorSwitch::MonitorSwitch(MixerStrip &strip) : strip_(strip) {
    setTitle("Monitor");
    setTooltip("Choose In, Auto or Off. Delete restores the track's default.");
    setWantsKeyboardFocus(true);
    setMouseClickGrabsKeyboardFocus(false);
}
bool MixerStrip::MonitorSwitch::hitTest(int x, int y) {
    // A short Arrangement row can draw the lowest pixels of the switch on the track's resize band.
    return (strip_.panel_.vertical() || getY() + y < strip_.getHeight() - TrackHeaderList::kSplitLine) &&
           juce::Component::hitTest(x, y);
}
void MixerStrip::MonitorSwitch::paint(juce::Graphics &g) {
    const auto bounds = getLocalBounds().toFloat();
    controls::oneOf(g, bounds, monitorLabels(), monitorIndex(strip_.record_.monitor));
    if (hasKeyboardFocus(false)) {
        g.setColour(look::accent);
        g.drawRoundedRectangle(bounds.reduced(look::hairline / 2), look::radiusControl, look::hairline);
    }
}
void MixerStrip::MonitorSwitch::mouseDown(const juce::MouseEvent &event) {
    // Use the strip's coordinates and event component for its existing hit and popup handling.
    strip_.mouseDown(event.getEventRelativeTo(&strip_));
}
bool MixerStrip::MonitorSwitch::keyPressed(const juce::KeyPress &key) {
    if (!isVisible() || (key != juce::KeyPress::deleteKey && key != juce::KeyPress::backspaceKey))
        return false;
    strip_.panel_.root.setMonitor(strip_.track_, std::nullopt);
    return true;
}
std::optional<MixerStrip::RoutingChooser> MixerStrip::routingChooserAt(juce::Point<int> at) const noexcept {
    const bool vertical = panel_.vertical();
    if (vertical ? io_ == 0 : !showsInOut())
        return std::nullopt;
    const auto on = [&](int mixerY, int row) {
        if (vertical)
            return juce::Rectangle<int>(4, kMixerTop + mixerY, getWidth() - 10, 13).contains(at);
        const int rows = std::max(1, (getHeight() - 1) / 17);
        return row < rows && juce::Rectangle<int>(5, 3 + 17 * row, 70, 13).contains(at);
    };
    if (kind_ == "master") {
        if (vertical && on(73, 0))
            return RoutingChooser::CueOut;
        if (on(103, 0))
            return RoutingChooser::MainOut;
        return std::nullopt;
    }
    if (!externalOutputRef().empty() && on(103, kind_ == "group" || kind_ == "return" ? 1 : (controllerLayout_ ? 5 : 4)))
        return RoutingChooser::AudioChannel;
    if (kind_ == "group" || kind_ == "return")
        return on(87, 0) ? std::optional{RoutingChooser::AudioTo} : std::nullopt;
    if (midi_) {
        if (on(15, 0))
            return RoutingChooser::MidiFrom;
        if (on(31, 1))
            return RoutingChooser::MidiChannel;
        if (controllerLayout_ && on(45, 2))
            return RoutingChooser::MidiLayout;
    }
    if (on(87, controllerLayout_ ? 4 : 3))
        return audio_ ? RoutingChooser::AudioTo : RoutingChooser::MidiTo;
    return std::nullopt;
}

juce::String MixerStrip::infoTitleAt(const juce::Component *target, juce::Point<int> at) const {
    const auto onControl = [target](const juce::Component &control) {
        return target == &control || control.isParentOf(target);
    };
    if (onControl(pan)) return kind_ == "master" ? "Main Pan" : "Track Pan";
    if (kind_ == "master" && onControl(volume)) return "Main Volume";
    if (onControl(solo)) return "Solo/Cue";
    if (onControl(cueVolume)) return "Preview/Cue Volume";
    if (onControl(monitor_) || (target == this && monitorBounds().contains(at))) return "Monitoring";
    if (onControl(prePost) || std::any_of(returnSwitches_.begin(), returnSwitches_.end(),
        [&](const auto &control) { return onControl(*control); })) return "Pre/Post Toggle";
    if (target != this) return {};
    if (panel_.vertical() && at.y < kTitleHeight) return "Track Title Bar";
    if (const auto chooser = routingChooserAt(at)) {
        switch (*chooser) {
        case RoutingChooser::MidiFrom: return "Input Type";
        case RoutingChooser::MidiChannel: return "Input Channel";
        case RoutingChooser::MidiLayout: return "MIDI Controller Layout";
        case RoutingChooser::AudioChannel:
        case RoutingChooser::MainOut:
        case RoutingChooser::CueOut: return "Output Channel";
        case RoutingChooser::MidiTo:
        case RoutingChooser::AudioTo: return "Output Type";
        }
    }
    if (kind_ == "audio" && onAudioInputChannel(at)) return "Input Channel";
    if (onAudioInput(at)) return "Input Type";
    if (panel_.vertical() && io_ > 0 && kind_ != "master" &&
        juce::Rectangle<int>(4, kMixerTop + 103, getWidth() - 10, 13).contains(at)) return "Output Channel";
    const int channelRow = controllerLayout_ ? 5 : 4;
    if (!panel_.vertical() && showsInOut() && (midi_ || kind_ == "audio") && (getHeight() - 1) / 17 > channelRow &&
        juce::Rectangle<int>(5, 3 + channelRow * 17, 70, 13).contains(at)) return "Output Channel";
    return {};
}

std::span<const std::pair<int, std::string>> MixerStrip::trackOutputs(bool mono) const {
    const auto &configured = mono ? panel_.root.monoAudioOutputs : panel_.root.externalAudioOutputs;
    if (configured) return configured();
    return {};
}

static std::string trackOutputRef(int first, bool mono) {
    return (mono ? "ext:mono:" : "ext:stereo:") + std::to_string(first + 1);
}

std::string_view MixerStrip::externalOutputRef() const noexcept {
    const auto *track = panel_.root.reader().findTrack(track_);
    if (audio_ && track && track->audioOutputMode == rows::TrackAudioOutputMode::ExtOut)
        return track->outputRef;
    return {};
}

std::pair<juce::String, bool> MixerStrip::outputChannel() const {
    const auto ref = externalOutputRef();
    if (ref.empty()) return {};
    const bool mono = ref.starts_with("ext:mono:");
    const auto left = std::string(ref.substr(mono ? 9 : 11));
    for (const auto &[first, label] : trackOutputs(mono))
        if (left == std::to_string(first + 1))
            return {juce::String::fromUTF8(label.c_str()), true};
    if (mono) return {juce::String(left), false};
    // The file grammar allows numbers beyond this device's address space.
    auto right = left;
    const auto digit = right.find_last_not_of('9');
    if (digit == std::string::npos) right = "1" + std::string(left.size(), '0');
    else {
        ++right[digit];
        right.replace(digit + 1, std::string::npos, right.size() - digit - 1, '0');
    }
    return {juce::String(left + "/" + right), false};
}

std::pair<int, bool> MixerStrip::selectedOutput(RoutingChooser chooser) const {
    const auto *project = panel_.root.reader().get();
    if (!project) return {};
    const auto &cue = project->cue;
    return chooser == RoutingChooser::MainOut ? std::pair{cue.firstMainOutputChannel, cue.monoMainOutput}
                                              : std::pair{cue.firstOutputChannel, cue.monoOutput};
}

std::pair<juce::String, bool> MixerStrip::monitorOutput(RoutingChooser chooser) const {
    const auto [first, mono] = selectedOutput(chooser);
    const auto &root = panel_.root;
    const auto grant = root.physicalOutputChannels ? root.physicalOutputChannels() : std::nullopt;
    return {monitorName(root, first, mono), monitorAvailable(root, first, mono, grant)};
}

juce::String MixerStrip::midiInputLabel(RoutingChooser chooser) const {
    const auto *track = panel_.root.reader().findTrack(track_);
    const auto choice = engine::midiInputChoice(track && track->inputRef ? std::string_view(*track->inputRef) : std::string_view{});
    if (chooser == RoutingChooser::MidiChannel)
        return choice.channel == 0 ? juce::String("All Channels") : juce::String(choice.channel);
    if (choice.port.empty())
        return "All Ins";
    const auto &ports = panel_.root.midiInputPorts;
    const auto selected = std::ranges::find(ports, choice.port, &MidiPortListing::id);
    return selected == ports.end() ? juce::String("Unavailable") : juce::String::fromUTF8(selected->name.c_str());
}
juce::PopupMenu MixerStrip::midiInputMenu(RoutingChooser chooser) {
    juce::PopupMenu menu;
    const auto *track = panel_.root.reader().findTrack(track_);
    const auto choice = engine::midiInputChoice(track && track->inputRef ? std::string_view(*track->inputRef) : std::string_view{});
    const auto safe = SafePointer<MixerStrip>(this);
    const auto add = [&](const juce::String &name, std::string_view endpoint, int channel) {
        menu.addItem(name, true, choice.port == endpoint && choice.channel == channel,
                     [safe, id = track_, port = std::string(endpoint), channel] {
                         if (safe)
                             safe->panel_.root.setMidiInput(id, port, channel);
                     });
    };
    if (chooser == RoutingChooser::MidiFrom) {
        add("All Ins", {}, choice.channel);
        for (const auto &port : panel_.root.midiInputPorts)
            add(juce::String::fromUTF8(port.name.c_str()), port.id, choice.channel);
    } else {
        add("All Channels", choice.port, 0);
        for (int channel = 1; channel <= 16; ++channel)
            add(juce::String(channel), choice.port, channel);
    }
    return menu;
}

juce::String MixerStrip::midiOutputLabel() const {
    const auto* trackNode = panel_.root.reader().findTrack(track_);
    if (trackNode && trackNode->midiTrackOutput) {
        const auto& route = *trackNode->midiTrackOutput;
        if (const auto* target = panel_.root.reader().findTrack(route.destination))
            return audioDestinationLabel(*target) + " / " + juce::String(route.channel);
        return "No Output";
    }
    if (!trackNode || !trackNode->midiOutput) return "No Output";
    const auto ports = panel_.root.midiTrackOutputs ? panel_.root.midiTrackOutputs() : std::vector<MidiPortListing>{};
    const auto port = std::ranges::find(ports, trackNode->midiOutput->port, &MidiPortListing::id);
    const auto name = port == ports.end() ? juce::String("Unavailable") : juce::String::fromUTF8(port->name.c_str());
    if (const auto zone = trackNode->midiOutput->mpeZone)
        return name + (zone->upper ? " / Upper MPE" : " / Lower MPE");
    return name + " / " + juce::String(trackNode->midiOutput->channel);
}

juce::PopupMenu MixerStrip::midiOutputMenu() {
    const auto safe = SafePointer<MixerStrip>(this);
    const auto* trackNode = panel_.root.reader().findTrack(track_);
    const auto current = trackNode ? trackNode->midiOutput : std::optional<rows::MidiOutput>{};
    const auto ports = panel_.root.midiTrackOutputs ? panel_.root.midiTrackOutputs() : std::vector<MidiPortListing>{};
    juce::PopupMenu menu;
    const auto internal = trackNode ? trackNode->midiTrackOutput : std::optional<rows::MidiTrackOutput>{};
    const bool routed = current.has_value() || internal.has_value();
    menu.addItem("No Output", routed, !routed, [safe, id = track_] {
        if (safe && safe->track_ == id)
            safe->panel_.root.setTrackMidiOutput(id, {});
    });
    const bool allowMpe = rows::midiMpeRoutingAvailable(panel_.root.editStore());
    for (const auto& port : ports) {
        juce::PopupMenu channels;
        const bool selectedPort = current && current->port == port.id;
        for (int channel = 1; channel <= 16; ++channel) {
            channels.addItem("Channel " + juce::String(channel), true,
                selectedPort && !current->mpeZone && current->channel == channel,
                [safe, id = track_, route = rows::MidiOutput{port.id, channel}] {
                    if (safe && safe->track_ == id)
                        safe->panel_.root.setTrackMidiOutput(id, route);
                });
        }
        if (allowMpe) {
            channels.addSeparator();
            const auto zone = selectedPort ? current->mpeZone : std::nullopt;
            const auto channel = selectedPort ? current->channel : 1;
            channels.addSubMenu("MPE", mpeOutputZoneMenu(zone,
                [safe, id = track_, route = rows::MidiOutput{port.id, channel}](engine::MpeOutputZone next) mutable {
                    if (safe && safe->track_ == id) {
                        route.mpeZone = next;
                        safe->panel_.root.setTrackMidiOutput(id, route);
                    }
                }));
        }
        menu.addSubMenu(juce::String::fromUTF8(port.name.c_str()), channels, true, nullptr, selectedPort);
    }
    if (panel_.root.editStore().db().tableExists("midi_track_outputs")) {
        auto candidate = rows::readModel(panel_.root.editStore());
        const auto sender = std::ranges::find(candidate.tracks, track_, &rows::Track::id);
        if (sender == candidate.tracks.end()) return menu;
        for (const auto& target : panel_.root.reader().tracks()) {
            if (!target || target->id == track_ || !isMidiTrack(*target)) continue;
            // Test the replacement, including dependencies through audio routes.
            sender->midiTrackOutput = rows::MidiTrackOutput{target->id, 1};
            if (engine::planGraph(candidate).cycle) continue;
            juce::PopupMenu channels;
            const bool selected = internal && internal->destination == target->id;
            for (int channel = 1; channel <= 16; ++channel) {
                channels.addItem("Channel " + juce::String(channel), true, selected && internal->channel == channel,
                    [safe, id = track_, route = rows::MidiTrackOutput{target->id, channel}] {
                        if (safe && safe->track_ == id) safe->panel_.root.setTrackMidiOutput(id, {}, route);
                    });
            }
            menu.addSubMenu(audioDestinationLabel(*target), channels, true, nullptr, selected);
        }
    }
    return menu;
}

bool MixerStrip::saveLayout(const CustomControllerLayout &value, const std::optional<CustomControllerLayout> &expected, int edo) {
    auto &owner = panel_.root;
    const auto current = owner.current();
    const auto *track = current ? current->findTrack(track_) : nullptr;
    if (!track || track->layoutEdo != edo || track->customLayout != expected || !value.fits(edo))
        return false;
    if (track->customLayout == value)
        return true;
    const auto subset = std::string(kControllerLayouts[static_cast<std::size_t>(value.mapTo)]);
    return owner.submitEdit("track.setControllerLayout",
                            {{"id", track_}, {"layout", "custom"},
                             {"custom", {{"key", value.key}, {"octave", value.octave}, {"pitchClass", value.pitchClass},
                                         {"mapTo", subset}, {"skipEvery", value.skipEvery}, {"octaveEvery", value.octaveEvery},
                                         {"unfilled", value.following ? "following" : "silence"}}}},
                            "MIDI Controller Layout");
}

void MixerStrip::configureLayout() {
    if (layoutEdo_ == 0 || !customLayout_)
        return;
    auto editor = std::make_unique<MidiLayoutEditor>(*customLayout_, layoutEdo_);
    editor->onSave = [safe = SafePointer<MixerStrip>(this), id = track_, edo = layoutEdo_]
                     (const auto &value, const auto &expected) {
        return safe && safe->track_ == id && safe->saveLayout(value, expected, edo);
    };
    if (onLayoutEditor) {
        onLayoutEditor(std::move(editor));
        return;
    }
    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle = editor->getTitle();
    options.content.setOwned(editor.release());
    options.componentToCentreAround = getTopLevelComponent();
    options.associatedComponent = getTopLevelComponent();
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    if (auto *dialog = options.launchAsync())
        dialog->setLookAndFeel(&getLookAndFeel());
}

void MixerStrip::showRoutingMenu(RoutingChooser chooser) {
    const auto safe = SafePointer<MixerStrip>(this);
    const auto configure = [&](juce::PopupMenu &menu, bool midi) {
        const auto &handler = midi ? panel_.root.configureMidiRouting : panel_.root.openAudioSettings;
        menu.addSeparator();
        menu.addItem("Configure...", static_cast<bool>(handler), false, [safe, midi] {
            if (safe) {
                const auto &action = midi ? safe->panel_.root.configureMidiRouting : safe->panel_.root.openAudioSettings;
                if (action)
                    action();
            }
        });
    };
    juce::PopupMenu menu;
    switch (chooser) {
    case RoutingChooser::MidiFrom:
    case RoutingChooser::MidiChannel:
        menu = midiInputMenu(chooser);
        configure(menu, true);
        break;
    case RoutingChooser::MidiLayout:
        for (std::size_t i = 0; i < layoutLabels.size(); ++i) {
            const auto value = static_cast<ControllerLayout>(i);
            menu.addItem(layoutLabels[i], true, !customLayout_ && controllerLayout_ == value, [safe, id = track_, value, i] {
                if (!safe || safe->track_ != id) return;
                auto &owner = safe->panel_.root;
                const auto current = owner.current();
                const auto *track = current ? current->findTrack(id) : nullptr;
                if (track && track->controllerLayout && (track->customLayout || track->controllerLayout != value))
                    owner.submitEdit("track.setControllerLayout", {{"id", id}, {"layout", std::string(kControllerLayouts[i])}},
                                     "MIDI Controller Layout");
            });
        }
        if (layoutEdo_ != 0 || customLayout_) {
            menu.addSeparator();
            menu.addItem(customLabel, layoutEdo_ != 0, customLayout_.has_value(), [safe, id = track_] {
                if (safe && safe->track_ == id && !safe->customLayout_)
                    safe->saveLayout({}, std::nullopt, safe->layoutEdo_);
            });
        }
        break;
    case RoutingChooser::MidiTo:
        menu = midiOutputMenu();
        configure(menu, true);
        break;
    case RoutingChooser::MainOut:
    case RoutingChooser::CueOut: {
        auto &owner = panel_.root;
        const auto grant = owner.physicalOutputChannels ? owner.physicalOutputChannels() : std::nullopt;
        const auto selected = selectedOutput(chooser);
        const auto add = [&](int first, bool mono) {
            if (!monitorAvailable(owner, first, mono, grant)) return;
            menu.addItem(monitorName(owner, first, mono), true, selected == std::pair{first, mono},
                         [safe, first, mono, chooser, track = track_, hadGrant = grant.has_value()] {
                if (!safe || safe->track_ != track || safe->kind_ != "master") return;
                auto &root = safe->panel_.root;
                const auto current = root.physicalOutputChannels ? root.physicalOutputChannels() : std::nullopt;
                if ((hadGrant && !current) || !monitorAvailable(root, first, mono, current)) return;
                if (chooser == RoutingChooser::MainOut)
                    root.setMainOutput(first, mono);
                else
                    root.setCueOutput(first, mono);
            });
        };
        const bool staged = hasTrackAudioOutputStorage(owner.editStore());
        for (int first = 0; first < engine::OutputChannelMap::maximumChannels; ++first) {
            if (staged || first % 2 == 0) add(first, false);
            if (staged) add(first, true);
        }
        if (chooser == RoutingChooser::CueOut && owner.physicalOutputChannels && !grant)
            menu.addItem("1/2", true, selected == std::pair{0, false}, [safe, track = track_] {
                if (safe && safe->track_ == track && safe->kind_ == "master" &&
                    safe->panel_.root.physicalOutputChannels && !safe->panel_.root.physicalOutputChannels())
                    safe->panel_.root.setCueOutput(0);
            });
        configure(menu, false);
        break;
    }
    case RoutingChooser::AudioChannel: {
        const auto [label, available] = outputChannel();
        if (!available && label.isNotEmpty()) menu.addItem(label, false, true, [] {});
        for (bool mono : {false, true}) {
            for (const auto &[first, name] : trackOutputs(mono)) {
                const auto ref = trackOutputRef(first, mono);
                menu.addItem(juce::String::fromUTF8(name.c_str()), true, ref == externalOutputRef(),
                             [safe, source = track_, first, mono, ref] {
                    if (!safe || safe->track_ != source || safe->externalOutputRef().empty()) return;
                    const auto outputs = safe->trackOutputs(mono);
                    if (std::ranges::find(outputs, first, &std::pair<int, std::string>::first) != outputs.end())
                        safe->panel_.root.setTrackAudioOutputMode(source, rows::TrackAudioOutputMode::ExtOut, ref);
                });
            }
        }
        break;
    }
    case RoutingChooser::AudioTo: {
        const auto *track = panel_.root.reader().findTrack(track_);
        const bool staged = track && hasTrackAudioOutputStorage(panel_.root.editStore());
        if (staged) {
            const bool enabled = !trackOutputs(false).empty() || !trackOutputs(true).empty();
            menu.addItem("Ext. Out", enabled, !externalOutputRef().empty(), [safe, source = track_] {
                if (!safe || safe->track_ != source || !safe->externalOutputRef().empty()) return;
                // Prefer the first configured pair, then a single channel on mono-only devices.
                for (bool mono : {false, true}) {
                    const auto outputs = safe->trackOutputs(mono);
                    if (outputs.empty()) continue;
                    safe->panel_.root.setTrackAudioOutputMode(source, rows::TrackAudioOutputMode::ExtOut,
                                                            trackOutputRef(outputs.front().first, mono));
                    break;
                }
            });
        }
        configure(menu, false);
        menu.addSeparator();
        auto choices = panel_.root.audioOutputChoices(track_);
        std::ranges::stable_partition(choices, [&](auto id) {
            const auto *target = panel_.root.reader().findTrack(id);
            return target && target->kind == "master";
        });
        for (const auto id : choices)
            if (const auto *destination = panel_.root.reader().findTrack(id)) {
                const auto label = audioDestinationLabel(*destination);
                const auto current = track && track->audioOutput ? *track->audioOutput : track ? track->parent : 0;
                const bool selected = (!track || track->audioOutputMode == rows::TrackAudioOutputMode::Normal) &&
                    (current == id || (current == 0 && destination->kind == "master"));
                menu.addItem(label, true, selected, [safe, source = track_, id] {
                    if (safe && safe->track_ == source)
                        safe->panel_.root.setTrackAudioOutput(source, id);
                });
            }
        if (staged) {
            menu.addSeparator();
            menu.addItem("Sends Only", true, track->audioOutputMode == rows::TrackAudioOutputMode::SendsOnly,
                         [safe, source = track_] {
                if (safe && safe->track_ == source)
                    safe->panel_.root.setTrackAudioOutputMode(source, rows::TrackAudioOutputMode::SendsOnly);
            });
        }
        break;
    }
    }
    if (onRoutingMenu) {
        onRoutingMenu(chooser, std::move(menu));
        return;
    }
    if (chooser == RoutingChooser::CueOut) {
        if (panel_.contextMenuPresenter) {
            panel_.contextMenuPresenter(std::move(menu));
            return;
        }
        if (!panel_.vertical()) {
            menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(&cueOut));
            return;
        }
    }
    menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(this).withMousePosition());
}
void MixerStrip::cueOutMenu() {
    if (kind_ == "master")
        showRoutingMenu(RoutingChooser::CueOut);
}
bool MixerStrip::onMonitorInOrAuto(juce::Point<int> at) const noexcept {
    const auto box = monitorBounds().toFloat();
    if (box.isEmpty())
        return false;
    const auto in = controls::oneOfCell(box, monitorLabels(), 0), automatic = controls::oneOfCell(box, monitorLabels(), 1);
    return in.getUnion(automatic).contains(at.toFloat());
}
juce::PopupMenu MixerStrip::monitorMenu() {
    juce::PopupMenu menu;
    const auto *t = panel_.root.reader().findTrack(track_);
    if (t == nullptr)
        return menu;
    const bool on = t->recording.keepMonitoringLatency;
    menu.addItem("Keep Monitoring Latency in Recorded Audio", !t->frozen && t->frozenByGroup == 0, on,
                 [safe = SafePointer<MixerStrip>(this), id = track_, on] {
                     if (safe && safe->track_ == id)
                         safe->panel_.root.setKeepMonitoringLatency(id, !on);
                 });
    return menu;
}
juce::String MixerStrip::audioDestinationLabel(const engine::TrackNode &destination) const {
    if (destination.kind == "master")
        return "Main";
    if ((destination.kind == "group" || isMidiTrack(destination)) && destination.name.starts_with('#')) {
        const auto rows = panel_.root.arrangement.geometry.rows(panel_.root.reader());
        if (const auto at = rows.find(destination.id); at < rows.size()) {
            const auto number = rows[at].number();
            if (destination.name == "# Group")
                return juce::String(static_cast<unsigned int>(number)) + "-Group";
            return juce::String::fromUTF8(displayName(destination.name, number).c_str());
        }
    }
    return juce::String::fromUTF8(destination.name.c_str());
}
juce::String MixerStrip::statusTextFor(const juce::Component *target) const {
    const auto on = [target](const juce::Component &control) { return target == &control || control.isParentOf(target); };
    const auto level = [](const juce::Slider &slider) {
        return (slider.getValue() <= slider.getMinimum() ? juce::String("-inf") : juce::String(slider.getValue(), 1)) + " dB";
    };
    if (on(volume)) return "Track Volume: " + level(volume);
    if (on(pan)) return "Track Panning: " + pan.textFromValueFunction(pan.getValue());
    if (on(cueVolume)) return "Preview Volume: " + level(cueVolume);
    for (std::size_t i = 0; i < sends_.size(); ++i)
        if (on(*sends_[i])) {
            const auto *destination = panel_.root.reader().findTrack(returns_[i]);
            if (!destination) return {};
            auto name = juce::String(destination->name);
            const auto prefix = letters_[i] + " ";
            if (name.startsWith(prefix)) name = name.substring(prefix.length());
            return letters_[i] + "-" + name + ": " + level(*sends_[i]);
        }
    return {};
}
juce::String MixerStrip::outputLabel() const {
    if (kind_ == "master")
        return monitorOutput(RoutingChooser::MainOut).first;
    if (!audio_)
        return midiOutputLabel();
    if (const auto *track = panel_.root.reader().findTrack(track_)) {
        if (track->audioOutputMode == rows::TrackAudioOutputMode::SendsOnly) return "Sends Only";
        if (track->audioOutputMode == rows::TrackAudioOutputMode::ExtOut) return "Ext. Out";
        if (const auto *target = panel_.root.reader().findTrack(track->audioOutput.value_or(track->parent)))
            return audioDestinationLabel(*target);
    }
    return "Main";
}
void MixerStrip::paintMixerInOut(juce::Graphics &g) const {
    // Live 12's In/Out section in the Mixer (manual, the Mixer in Arrangement View): where the track
    // records from, its monitoring, where it plays to, each under its label; a return's output only,
    // level with the tracks'; Main's Cue Out and Main Out.
    const int top = kMixerTop, w = getWidth() - 2;
    auto label = [&](int y, const char *text) {
        g.setColour(look::text);
        g.setFont(look::font(look::fontBody, true));
        g.drawText(text, 5, top + y, w - 10, 13, juce::Justification::centredLeft);
    };
    auto chooser = [&](int y, const juce::String &text, bool enabled) {
        drawChooser(g, {4.f, static_cast<float>(top + y), static_cast<float>(w - 8), 13.f}, text, enabled);
    };
    if (kind_ == "master") {
        const auto cue = monitorOutput(RoutingChooser::CueOut);
        const auto main = monitorOutput(RoutingChooser::MainOut);
        label(60, "Cue Out");
        chooser(73, cue.first, cue.second);
        label(90, "Main Out");
        chooser(103, main.first, main.second);
        return;
    }
    if (kind_ == "return" || kind_ == "group") {
        label(74, "Audio To");
        chooser(87, outputLabel(), true);
        const auto [name, enabled] = outputChannel();
        chooser(103, name, enabled);
        return;
    }
    label(2, midi_ ? "MIDI From" : "Audio From");
    const bool resampling = audioInputIsResampling();
    const auto trackInput = trackAudioInput();
    const auto inputChannelLabel = trackInput ? inputTapLabel(*trackInput) :
        resampling ? "Stereo" : audioInputLabel();
    const bool audioChannelEnabled = trackInput.has_value() ||
        (!resampling && static_cast<bool>(panel_.root.externalAudioInputs));
    chooser(15, midi_ ? midiInputLabel(RoutingChooser::MidiFrom) : audioInputSourceLabel(), true);
    chooser(31, midi_ ? midiInputLabel(RoutingChooser::MidiChannel) : juce::String(inputChannelLabel),
            midi_ || audioChannelEnabled);
    if (controllerLayout_)
        drawChooser(g, {4.f, static_cast<float>(top + 45), static_cast<float>(w - 8 - (layoutEdo_ != 0 ? configureWidth : 0)), 13.f},
                    customLayout_ ? customLabel : layoutLabels[static_cast<std::size_t>(*controllerLayout_)], true);
    else
        label(46, "Monitor");
    label(74, audio_ ? "Audio To" : "MIDI To");
    chooser(87, outputLabel(), true);
    const auto [name, enabled] = outputChannel();
    chooser(103, name, enabled);
}
bool MixerStrip::updateLevels(Levels &levels, const engine::StripMeter *meter, const MixerPeaks &peaks,
                              double now, double seconds, bool firstFrame) {
    // The window's ballistics: the level falls from where it was drawn; the peak line holds
    // kPeakHoldSeconds from its last rise, then falls for the part of this frame past the hold.
    bool meterChanged = false;
    for (std::size_t channel = 0; channel < levels.size(); ++channel) {
        auto &level = levels[channel];
        const auto *readout = meter != nullptr ? &meter->stereo[channel] : nullptr;
        const float peakNow = peaks.channels[channel];
        const float rmsNow = readout != nullptr ? readout->rms.load(std::memory_order_relaxed) : 0.f;
        const float rms = !firstFrame && rmsNow > level.rms
            ? std::min(rmsNow, level.rms + rmsNow * static_cast<float>(seconds / kLevelRiseSeconds))
            : fallen(level.rms, rmsNow, seconds, kLevelFallDbPerSecond);
        float peak = level.peak;
        if (peakNow >= level.peak) {
            peak = peakNow;
            level.peakSince = now;
        } else if (const double falling = std::min(seconds, now - level.peakSince - kPeakHoldSeconds); falling > 0)
            peak = fallen(level.peak, peakNow, falling, kPeakFallDbPerSecond);
        meterChanged = meterChanged || peak != level.peak || rms != level.rms;
        level.peak = peak;
        level.rms = rms;
    }
    return meterChanged;
}
void MixerStrip::paintMeter(juce::Graphics &g, juce::Rectangle<int> area) const {
    paintLevels(g, area, levels_, meter_, panel_.vertical(), !externalOutputRef().empty() && !outputChannel().second,
                mixerBottom() - mixerTop());
}
void MixerStrip::paintLevels(juce::Graphics &g, juce::Rectangle<int> area, const Levels &levels,
                             const engine::StripMeter *meter, bool vertical, bool unavailable, int sectionHeight) {
    const int height = area.getHeight();
    if (height <= 0)
        return;
    auto depth = [height](float amplitude) {
        return static_cast<int>(height * stripMeterDepth(20. * std::log10(std::max(amplitude, 1.e-6f))));
    };
    const int width = vertical ? 6 : area.getWidth() / 2 - 1;
    const std::array columns{area.withWidth(width), area.withTrimmedLeft(width + (vertical ? 1 : 2))};
    const auto warmTop = look::record.interpolatedWith(look::lock, .5f);
    const float start = static_cast<float>(area.getY() + height * stripMeterDepth(-15.));
    const float zero = static_cast<float>(area.getY() + height * stripMeterDepth(0.));
    juce::ColourGradient gradient(look::meterLevel, 0.f, start, warmTop, 0.f, zero, false);
    gradient.addColour(.5, look::handle);
    gradient.addColour(.8, look::lock);
    for (std::size_t channel = 0; channel < columns.size(); ++channel) {
        const auto &column = columns[channel];
        const auto &level = levels[channel];
        g.setColour(look::display);
        g.fillRect(column);
        // SC-622: a group switched off shows, in grey, the level its tracks would give.
        const bool off = meter != nullptr && meter->off.load(std::memory_order_relaxed);
        const auto colour = off ? look::mutedClip : unavailable ? look::value : look::meterLevel;
        g.setColour(colour.interpolatedWith(look::display, .6f));
        g.fillRect(column.withTrimmedTop(depth(level.peak)));
        if (off || unavailable)
            g.setColour(colour);
        else
            g.setGradientFill(gradient);
        // A sine's RMS x sqrt 2 is its peak; a squarer wave's lies above it, where the bar must not go.
        g.fillRect(column.withTrimmedTop(depth(std::min(level.peak, level.rms * std::numbers::sqrt2_v<float>))));
        if (!off && level.peak > 1.f) {
            g.setColour(look::record);
            g.fillRect(column.withHeight(std::max(0, depth(1.f) - 1)));
        } else if (level.peak > 1.e-6f) {
            g.setColour(off || unavailable ? colour : look::meterPeak);
            g.fillRect(column.getX(), column.getY() + depth(level.peak), column.getWidth(), 1);
        }
    }
    if (!vertical)
        return;
    g.setFont(look::font(look::fontBody));
    for (int db : meterNumbers(sectionHeight)) {
        const int y = area.getY() + static_cast<int>(height * stripMeterDepth(db));
        g.setColour(look::text);
        g.fillRect(area.getRight() + 5, y, 3, 1);
        g.drawText(juce::String(std::abs(db)), area.getRight() + 11, y - 7, 24, 14,
                   juce::Justification::centredLeft);
    }
}
bool MixerStrip::hitTest(int x, int y) {
    // Above or below the lanes the panel's frame stands in front (MixerPanel::paintOverChildren),
    // so a click there is not this row's, nor any of its controls'.
    if (!panel_.rowsBand().contains(getY() + y))
        return false;
    return juce::Component::hitTest(x, y);
}
void MixerStrip::mouseDoubleClick(const juce::MouseEvent &e) {
    // Live: a track's title bar, double-clicked, brings up the Device View with its devices.
    if (!panel_.vertical() || e.eventComponent != this || e.y >= kTitleHeight || track_ == 0)
        return;
    panel_.root.arrangement.geometry.selection.track = track_;
    panel_.root.arrangement.geometry.selection.toTrack = 0;
    panel_.root.arrangement.geometry.selection.picked.clear();
    panel_.root.publishSelection(AdiRootComponent::SelectionOrigin::Mixer);
    panel_.root.showDeviceView();
}
bool MixerStrip::isInterestedInDragSource(const SourceDetails &details) {
    return track_ != 0 && (panel_.root.browser.acceptsDeviceDrop(details) ||
                           !BrowserPanel::droppedFiles(details.description).isEmpty());
}
void MixerStrip::setDropPreview(bool on) {
    if (dropPreview_ == on)
        return;
    dropPreview_ = on;
    repaint();
}
void MixerStrip::itemDragMove(const SourceDetails &details) {
    if (track_ != 0 && panel_.root.browser.acceptsDeviceDrop(details))
        setDropPreview(true);
    else
        fileDragEnter(BrowserPanel::droppedFiles(details.description), details.localPosition.x, details.localPosition.y);
}
void MixerStrip::itemDragExit(const SourceDetails &) { setDropPreview(false); }
void MixerStrip::itemDropped(const SourceDetails &details) {
    setDropPreview(false);
    if (track_ == 0)
        return;
    if (panel_.root.browser.acceptsDeviceDrop(details)) {
        panel_.root.browser.loadDroppedDevice(details, track_);
        return;
    }
    filesDropped(BrowserPanel::droppedFiles(details.description), details.localPosition.x, details.localPosition.y);
}
bool MixerStrip::isInterestedInFileDrag(const juce::StringArray &files) {
    return track_ != 0 && (isMediaFileDrag(files) || isLibraryClipDrag(files));
}
void MixerStrip::fileDragEnter(const juce::StringArray &files, int, int) {
    const auto current = panel_.root.current();
    const auto *target = current && track_ != 0 ? current->findTrack(track_) : nullptr;
    const auto &kind = target ? target->kind : kind_;
    const bool libraryClip = isLibraryClipDrag(files) &&
                             (kind == "audio" || kind == "midi" || kind == "instrument");
    const auto midiCount = static_cast<int>(std::count_if(files.begin(), files.end(), isMidiFileDrop));
    const int audioCount = files.size() - midiCount;
    const bool takesMidi = midiCount > 0 && panel_.root.takesContent(track_, true);
    const bool takesAudio = !libraryClip && audioCount > 0 && kind == "audio";
    const bool instrument = !libraryClip && midiCount == 0 && audioCount == 1 &&
                            panel_.root.loadSampleInstrument && panel_.root.sampleInstrumentTarget(track_);
    setDropPreview(track_ != 0 && !files.isEmpty() &&
                   (libraryClip || takesMidi || takesAudio || instrument));
}
void MixerStrip::fileDragExit(const juce::StringArray &) { setDropPreview(false); }
void MixerStrip::filesDropped(const juce::StringArray &files, int, int) {
    setDropPreview(false);
    if (track_ == 0 || files.isEmpty())
        return;
    auto &lanes = panel_.root.arrangement;
    if (lanes.canvas.isShowing())
        focusIfShowing(lanes.canvas);
    else
        focusIfShowing(*this);
    panel_.root.dropMediaPaths(files, track_, lanes.geometry.selection.insert,
                               juce::ModifierKeys::currentModifiers.isCommandDown(), false);
}
std::optional<bool> MixerStrip::splitLine(const juce::MouseEvent &e) const noexcept {
    if (panel_.vertical() || track_ == 0 || e.eventComponent != this) return {};
    const auto rows = panel_.root.arrangement.geometry.rows(panel_.root.reader());
    const auto at = rows.find(track_);
    if (at >= rows.size()) return {};
    const bool anchored = rows[at].place.foot();
    if (!TrackHeaderList::onResizeEdge(e.y, getHeight(), anchored)) return {};
    return anchored;
}
void MixerStrip::mouseMove(const juce::MouseEvent &e) {
    setMouseCursor(splitLine(e) ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::NormalCursor);
}
void MixerStrip::mouseDrag(const juce::MouseEvent &e) {
    if (titleDrag_) {
        auto &drag = *titleDrag_;
        const auto at = e.getEventRelativeTo(&panel_).getPosition();
        if (drag.generation != panel_.root.committedGeneration()) {
            titleDrag_.reset();
            panel_.previewTrackDrop(std::nullopt);
        } else if (drag.moving || movedPastSlop(e)) {
            if (!drag.moving)
                focusIfShowing(panel_);
            drag.moving = true;
            drag.last = at;
            if (panel_.getLocalBounds().contains(at))
                panel_.previewTrackDrop(panel_.trackDropAt(at.x, drag.movingReturn));
            else
                panel_.previewTrackDrop(std::nullopt);
        }
        return;
    }
    resizeMoved_ = resizeMoved_ || movedPastSlop(e);
    if (resizeFrom_ < 0 || !resizeMoved_)
        return;
    auto &view = panel_.root.arrangement;
    resizeDelta_ = e.getDistanceFromDragStartY();
    resizeFrom_ += view.dragTrackHeight(track_, resizeFrom_ + (resizeFromTop_ ? -resizeDelta_ : resizeDelta_),
                                        e.mods.isAltDown());
}
void MixerStrip::mouseUp(const juce::MouseEvent &e) {
    if (const auto drag = std::exchange(titleDrag_, std::nullopt)) {
        const auto preview = panel_.trackDrop_;
        panel_.previewTrackDrop(std::nullopt);
        if (drag->generation != panel_.root.committedGeneration())
            return;
        if (drag->moving || movedPastSlop(e)) {
            const auto at = e.getEventRelativeTo(&panel_).getPosition();
            if (drag->moving && drag->last == at) {
                if (preview)
                    panel_.root.moveTracks(drag->source, preview->target);
            } else if (panel_.getLocalBounds().contains(at))
                panel_.root.moveTracks(drag->source, panel_.trackDropAt(at.x, drag->movingReturn).target);
        } else if (drag->selectOnRelease) {
            selectTitle(drag->source);
            panel_.root.publishSelection(AdiRootComponent::SelectionOrigin::Mixer);
            panel_.root.arrangement.changed();
        }
        return;
    }
    if (resizeFrom_ < 0)
        return;
    if (e.getDistanceFromDragStartY() != resizeDelta_ && (e.mouseWasDraggedSinceMouseDown() || movedPastSlop(e)))
        mouseDrag(e);
    resizeFrom_ = -1;
    dragging_ = false;
    panel_.root.arrangement.changed();
}
void MixerStrip::trackTitleMenu(juce::Point<int> where) {
    const auto track = track_;
    const auto current = panel_.root.current();
    if (!current || !current->findTrack(track))
        return;
    auto &view = panel_.root.arrangement;
    view.canvas.clearAutomationSelection();
    auto &selection = view.geometry.selection;
    const bool tracksSelected = current->findTrack(selection.track) && selection.clip == 0 &&
                                selection.pickedClips.empty() && selection.start == selection.end &&
                                view.selectedLocator == 0 && view.selectedMeter < 0 && !view.loopSelected;
    if (!tracksSelected || !view.geometry.inSelection(view.reader(), track)) {
        selection.track = track;
        selection.toTrack = 0;
        selection.picked.clear();
    }
    selection.clearMaterial();
    view.selectedLocator = 0;
    view.selectedMeter = -1;
    view.loopSelected = false;
    view.scrub.repaint();
    focusIfShowing(*this);
    panel_.root.publishSelection(AdiRootComponent::SelectionOrigin::Mixer);
    view.changed();
    panel_.showContextMenu(view.headerMenu(track, true), where);
}
void MixerStrip::selectTitle(std::int64_t track) {
    auto &selection = panel_.root.arrangement.geometry.selection;
    selection.track = track;
    selection.toTrack = 0;
    selection.picked.clear();
}
void MixerStrip::mouseDown(const juce::MouseEvent &e) {
    if (delay.isVisible() && delay.isEnabled() && e.eventComponent == this && e.mods.isLeftButtonDown() &&
        !e.mods.isPopupMenu() && delayUnitBounds().contains(e.getPosition())) {
        auto &units = panel_.root.mixer.sampleDelayUnits_;
        if (!units.erase(track_))
            units.insert(track_);
        for (auto *panel : {&panel_.root.mixer, &panel_.root.mixerView})
            for (const auto &strip : panel->strips())
                if (strip->track() == track_) {
                    strip->frame(true);
                    strip->repaint();
                }
        return;
    }
    resizeMoved_ = false;
    resizeDelta_ = 0;
    if (std::exchange(titleDrag_, std::nullopt))
        panel_.previewTrackDrop(std::nullopt);
    if (const auto edge = splitLine(e); edge && !e.mods.isPopupMenu()) {
        // Kept bound to its track while the drag resizes the rows (MixerPanel::place).
        resizeFrom_ = panel_.root.arrangement.geometry.heightFor(track_);
        resizeFromTop_ = *edge;
        dragging_ = true;
        return;
    }
    if (panel_.vertical() && shown_ > 0 && (!sends_.empty() || !returnSwitches_.empty()) &&
        e.eventComponent == this && e.mods.isLeftButtonDown() && !e.mods.isPopupMenu()) {
        const auto first = panel_.firstSend(shown_);
        if (first > 0 && sendArrowBounds(false).contains(e.getPosition())) {
            panel_.scrollSendsBy(-1, shown_);
            return;
        }
        if (first + shown_ < panel_.sendReturns_.size() && sendArrowBounds(true).contains(e.getPosition())) {
            panel_.scrollSendsBy(1, shown_);
            return;
        }
    }
    auto &root = panel_.root;
    const bool chooseEnvelope = root.automationMode() && e.mods.isLeftButtonDown() && !e.mods.isPopupMenu();
    const auto onControl = [&](const juce::Component &control) {
        return e.eventComponent == &control ||
               (dynamic_cast<const juce::Label *>(e.eventComponent) != nullptr &&
                e.eventComponent->getParentComponent() == &control);
    };
    // A send's own clicks, and an off send's, which reach the strip: its menu, or what it waits for.
    for (std::size_t i = 0; i < sends_.size(); ++i) {
        auto &knob = *sends_[i];
        const bool own = onControl(knob);
        if (!own && !(e.eventComponent == this && knob.isVisible() && knob.getBounds().contains(e.getPosition())))
            continue;
        if (e.mods.isPopupMenu())
            sendMenu(i);
        else if (!own)
            root.say("This send is off. Right-click it for Enable Send.");
        else if (chooseEnvelope && i < returns_.size())
            followSendAutomation(returns_[i]);
        return;
    }
    if (e.eventComponent == this && openRoutingAt(e.getPosition()))
        return;
    // A click on a Mixer View strip's title bar selects its track, as a click on its header does
    // (Live 12 manual 18.1): Ctrl/Cmd+click picks it apart or lets it go, Shift+click reaches across
    // the tracks between. So Ctrl+G after picking strips groups them (walk-B B10).
    if (panel_.vertical() && e.eventComponent == this && e.y < kTitleHeight && track_ != 0) {
        if (e.mods.isPopupMenu()) {
            trackTitleMenu(e.getScreenPosition());
            return;
        }
        focusIfShowing(*this);
        const auto &reader = panel_.root.reader();
        auto &arrangement = panel_.root.arrangement;
        arrangement.canvas.clearAutomationSelection();
        auto &geometry = arrangement.geometry;
        auto &selection = geometry.selection;
        selection.clearMaterial();
        if (e.mods.isLeftButtonDown() && !e.mods.isAnyModifierKeyDown() && kind_ != "master") {
            // The pool can rebind this strip as the Mixer scrolls. Keep the pressed track's ID.
            const bool deferSelection = geometry.inSelection(reader, track_) &&
                                        geometry.selectedTracks(reader).size() > 1;
            titleDrag_ = TitleDrag{track_, panel_.root.committedGeneration(), e.getEventRelativeTo(&panel_).getPosition(),
                                   kind_ == "return", deferSelection};
            if (deferSelection) {
                panel_.root.arrangement.changed();
                return;
            }
        }
        if (e.mods.isCommandDown() && selection.track != 0) {
            auto &picked = selection.picked;
            if (track_ != selection.track) {
                if (const auto at = std::find(picked.begin(), picked.end(), track_); at != picked.end())
                    picked.erase(at);
                else
                    picked.push_back(track_);
            }
        } else if (e.mods.isShiftDown() && selection.track != 0)
            selection.toTrack = track_ == selection.track ? 0 : track_;
        else
            selectTitle(track_);
        panel_.root.publishSelection(AdiRootComponent::SelectionOrigin::Mixer);
        panel_.root.arrangement.changed();
        return;
    }
    if (chooseEnvelope) {
        if (onControl(pan))
            root.followAutomation(track_, panTarget(track_));
        else if (onControl(volume))
            root.followAutomation(track_, volumeTarget(track_));
    }
    if (!e.mods.isPopupMenu()) {
        // A click on In, Auto or Off sets the track's monitoring (manual 21.4), the selected tracks
        // together when it is among them.
        if (e.eventComponent == this)
            if (const auto mode = monitorAt(e.getPosition())) {
                focusIfShowing(monitor_);
                panel_.root.setMonitor(track_, *mode);
            }
        return;
    }
    if (e.eventComponent == this && onMonitorInOrAuto(e.getPosition())) {
        monitorMenu().showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(this).withMousePosition());
        return;
    }
    if (onControl(pan))
        panMenu();
    else if (onControl(volume))
        volumeMenu();
    else
        panel_.contextMenu(e.getScreenPosition());
}
bool MixerStrip::syncSends(const std::vector<DevicePanelData> *devices) {
    const auto &reader = panel_.root.reader();
    const auto *t = reader.findTrack(track_);
    // A track's knobs go to the top-level returns and its own groups' (DF-W33); Main's switches to
    // every return.
    if (t != nullptr && t->kind == "master")
        returnsInOrder(reader.tracks(), order_);
    else
        returnsFor(reader.tracks(), track_, order_);
    static const std::string none;
    const std::string &kind = t != nullptr ? t->kind : none;
    const bool midi = t != nullptr && isMidiTrack(*t);
    const bool audio = t == nullptr || hasAudioMixer(*t, devices);
    const bool grouped = t != nullptr && t->parent != 0;
    // A send knob per return on every track with an audio mixer but Main; on Main's Mixer View
    // strip, each return's Pre/Post switch instead (Live's Mixer).
    const auto knobs = t != nullptr && hasSends(*t) && audio ? order_.size() : 0;
    const auto switches = kind == "master" && panel_.vertical() ? order_.size() : 0;
    // A letter follows its group's name and the group it sits in, which the ids alone don't show.
    bool sameLetters = letterCodes_.size() == order_.size();
    for (std::size_t i = 0; sameLetters && i < order_.size(); ++i) {
        std::array<char, 2> letter{};
        const auto n = returnLetter(reader.tracks(), order_[i], letter);
        sameLetters = letterCodes_[i] == std::array<char, 2>{letter[0], n > 1 ? letter[1] : '\0'};
    }
    if (sameLetters && order_ == returns_ && kind == kind_ && knobs == sends_.size() && switches == returnSwitches_.size() &&
        midi == midi_ && audio == audio_ && grouped == inGroup_)
        return false;
    const bool lostAudioMixer = dragging_ && audio_ && !audio;
    bool lostDraggedSend = false;
    if (draggedSendReturn_) {
        const auto oldAt = std::find(returns_.begin(), returns_.end(), *draggedSendReturn_);
        const auto newAt = std::find(order_.begin(), order_.end(), *draggedSendReturn_);
        const bool keptAtSameSlot = oldAt != returns_.end() && newAt != order_.end() &&
            static_cast<std::size_t>(oldAt - returns_.begin()) == static_cast<std::size_t>(newAt - order_.begin()) &&
            static_cast<std::size_t>(newAt - order_.begin()) < knobs;
        lostDraggedSend = !keptAtSameSlot;
    }
    kind_ = kind;
    midi_ = midi;
    audio_ = audio;
    inGroup_ = grouped;
    if (lostAudioMixer || lostDraggedSend) {
        const juce::Component::SafePointer<MixerStrip> alive(this);
        cancelDrags(true);
        if (!alive) return false;
    }
    returns_ = order_;
    sends_.resize(std::min(sends_.size(), knobs));
    while (sends_.size() < knobs)
        sends_.push_back(makeSend(sends_.size()));
    // Each knob named for its return's letter, which a grouped return or a moved one changes.
    letters_.clear();
    letterCodes_.clear();
    for (std::size_t i = 0; i < returns_.size(); ++i) {
        std::array<char, 2> letter{};
        const auto n = returnLetter(reader.tracks(), returns_[i], letter);
        letters_.push_back(juce::String(letter.data(), n));
        letterCodes_.push_back({letter[0], n > 1 ? letter[1] : '\0'});
        if (i < sends_.size()) {
            sends_[i]->setTitle("Send " + letters_.back());
            sends_[i]->setTooltip("Sets how much of the track goes to return track " + letters_.back() + ".");
        }
    }
    returnSwitches_.resize(std::min(returnSwitches_.size(), switches));
    while (returnSwitches_.size() < switches) {
        auto button = std::make_unique<juce::TextButton>("Post");
        const auto index = returnSwitches_.size();
        button->setTooltip("Whether this return's sends tap before or after their tracks' faders.");
        button->setClickingTogglesState(false);
        button->setColour(juce::TextButton::buttonColourId, look::button);
        button->setColour(juce::TextButton::buttonOnColourId, look::accent);
        button->setMouseClickGrabsKeyboardFocus(false);
        button->getProperties().set("live.font", static_cast<double>(look::fontLabel));
        button->onClick = [this, index] {
            if (index < returns_.size())
                throwPrePost(returns_[index]);
        };
        addAndMakeVisible(*button);
        returnSwitches_.push_back(std::move(button));
    }
    // Each switch titled for its return's letter, which a rename or a move changes.
    for (std::size_t i = 0; i < returnSwitches_.size(); ++i)
        returnSwitches_[i]->setTitle("Pre/Post " + (i < letters_.size() ? letters_[i] : juce::String()));
    sendOn_.resize(knobs);
    resized();
    repaint();
    return true;
}
void MixerStrip::throwPrePost(std::int64_t ret) {
    // From the CURRENT cell (ADR-0201): the return's own switch thrown, one op and one undo step,
    // which the engine spreads over every send into the return; it holds with no send (#405). A
    // mixed switch goes to Post first, every send's own tap cleared (the engine's click, ADR-0247 d2).
    const auto current = panel_.root.current();
    if (!current)
        return;
    panel_.root.submitEdits({clickReturnSendTap(ret)});
}
std::unique_ptr<juce::Slider> MixerStrip::makeSend(std::size_t index) {
    auto knob = std::make_unique<ValueSlider>();
    if (panel_.vertical()) {
        knob->setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        knob->setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    } else {
        // Live's send box: the number in it, filled in blue and dragged up or down as the volume's.
        knob->setSliderStyle(juce::Slider::LinearBarVertical);
        knob->setTextBoxStyle(juce::Slider::TextBoxLeft, false, 0, 0);
        knob->setSliderSnapsToMousePosition(false);
        knob->setColour(juce::Slider::textBoxTextColourId, look::text);
    }
    // Live 12 send readings (SC-611, M1-13, LIVE-REFERENCE). Interpolate in dB
    // between the observed positions, using the same segments for display and drag.
    using SendScale = std::array<double, 9>;
    static constexpr SendScale travel{0., .10, .248, .50, .575, .745, .857, .945, 1.};
    static constexpr SendScale levels{kSendFloorDb, -53., -35., -19., -17., -10.2, -5.7, -2.2, kSendTopDb};
    const auto interpolate = [](double value, const SendScale &from, const SendScale &to) {
        if (value <= from.front()) return to.front();
        for (std::size_t i = 1; i < from.size(); ++i)
            if (value <= from[i])
                return std::lerp(to[i - 1], to[i], (value - from[i - 1]) / (from[i] - from[i - 1]));
        return to.back();
    };
    setSliderRange(*knob, kSendFloorDb, kSendTopDb, .01,
        [interpolate](double, double, double position) { return interpolate(position, travel, levels); },
        [interpolate](double, double, double db) { return interpolate(db, levels, travel); });
    knob->textFromValueFunction = [](double v) {
        if (v <= kSendFloorDb)
            return juce::String("-inf");
        return std::abs(v - std::round(v)) < .005 ? juce::String(static_cast<int>(std::lround(v)))
                                                  : juce::String(v, 1);
    };
    knob->setValue(kSendFloorDb, juce::dontSendNotification);
    knob->updateText();
    const auto letter = juce::String::charToString(static_cast<juce::juce_wchar>('A' + index % 26));
    knob->setTitle("Send " + letter);
    knob->setTooltip("Sets how much of the track goes to return track " + letter + ".");
    knob->valueFromTextFunction = [control = knob.get()](const juce::String &text) {
        return levelValue(text, kSendFloorDb).value_or(control->getValue());
    };
    knob->beforeValueKey = [this, index](const juce::KeyPress &key) {
        if (!deleteEnvelopeKey(key))
            return false;
        const auto snapshot = panel_.root.current();
        if (snapshot && index < returns_.size())
            if (const auto *send = findSend(snapshot->sends, track_, returns_[index]))
                panel_.root.deleteControlAutomation(sendTarget(send->id, {}));
        return true;
    };
    knob->enableValueEdits(kSendFloorDb, 1.); // SC-630: 1 dB per arrow, 0.1 dB with Shift.
    knob->applyInputSettings(panel_.root.commandSettings());
    knob->setScrollWheelEnabled(false);
    // A drag is one undo step: it commits when the mouse lets go. A typed value commits at once.
    // A send that has its row is dragged live, as the fader is (MX-23); one with none yet is made when
    // the mouse lets go (its row and id come with the commit).
    knob->onDragStart = [this, index, control = knob.get()] {
        dragging_ = true;
        if (control->isDiscreteEdit())
            return;
        cancelled_ = false;
        draggedSendReturn_ = index < returns_.size() ? std::optional<std::int64_t>(returns_[index]) : std::nullopt;
        focusIfShowing(*this);
        const auto current = panel_.root.current();
        if (current && index < returns_.size())
            if (const auto *send = findSend(current->sends, track_, returns_[index]))
                beginLive(*control, gesture::ScalarKind::RoutingGain, send->id,
                          {kSendFloorDb, kSendTopDb, kSendSilenceDb}, sendLevelLabel(current->tracks, returns_[index]));
    };
    knob->onDragEnd = [this, index, control = knob.get()] {
        dragging_ = false;
        draggedSendReturn_.reset();
        if (!control->isCancellingDrag() && (control->isDiscreteEdit() || !endLive()))
            commitSend(index);
    };
    knob->onValueChange = [this, index, control = knob.get()] {
        if (live_ && !control->isDiscreteEdit())
            panel_.root.mixerDrag(sends_[index]->getValue());
        else if (!dragging_)
            commitSend(index);
    };
    knob->addMouseListener(this, true);
    addAndMakeVisible(*knob);
    return knob;
}
void MixerStrip::beginLive(const ValueSlider &control, gesture::ScalarKind kind, std::int64_t id,
                           gesture::ScalarControlDomain domain, const std::string &label) {
    live_ = false;
    cancelled_ = false;
    if (!panel_.root.beginMixerDrag)
        return;
    const bool pointerDrag = control.isPointerDrag();
    panel_.root.settleRemoteMidi();
    // The button may already be up when a quick drag starts. Keep typed values, resets and
    // accessibility changes local to the clicked control.
    if (!pointerDrag && !juce::ModifierKeys::currentModifiers.isAnyMouseButtonDown())
        return;
    // The selected tracks go together when the dragged one is among them (a send by its track's place).
    std::vector<std::int64_t> selected;
    const auto picked = panel_.root.arrangement.geometry.selectedTracks(panel_.root.reader());
    const bool together = std::find(picked.begin(), picked.end(), track_) != picked.end() && picked.size() > 1;
    if (together && kind != gesture::ScalarKind::RoutingGain) {
        selected = picked;
    } else if (together) {
        if (const auto current = panel_.root.current()) {
            const auto publication = panel_.root.devices.publication ? panel_.root.devices.publication() : nullptr;
            selected = selectedSendRows(*current, id, picked, [&](const engine::TrackNode &peer) {
                return hasAudioMixer(peer, publication.get());
            });
        }
    }
    if (kind == gesture::ScalarKind::RoutingGain &&
        !panel_.root.checkSendPaths(selected.empty() ? std::vector<std::int64_t>{id} : selected)) {
        cancelled_ = true;
        return;
    }
    // Begun where the rows stand: heard from the first move, and a click that does not move writes nothing.
    live_ = panel_.root.beginMixerDrag({kind, id, selected, domain}, std::nullopt, label);
    if (live_)
        focusIfShowing(*this); // Esc during the drag reaches keyPressed
    else
        panel_.root.say(panel_.root.error().empty() ? "This control cannot be dragged live." : panel_.root.error());
}
bool MixerStrip::endLive() {
    if (cancelled_) {
        // Esc put the values back; the release commits nothing, and the controls show the rows again.
        cancelled_ = false;
        frame(true);
        return true;
    }
    if (!live_)
        return false;
    live_ = false;
    if (panel_.root.endMixerDrag)
        panel_.root.endMixerDrag();
    return true;
}
bool MixerStrip::cancelTitleDrag() {
    if (!std::exchange(titleDrag_, std::nullopt))
        return false;
    panel_.previewTrackDrop(std::nullopt);
    return true;
}
bool MixerStrip::cancelDrags(bool lostTarget) {
    const juce::Component::SafePointer<MixerStrip> alive(this);
    bool cancelled = cancelTitleDrag();
    if (resizeFrom_ >= 0) {
        resizeFrom_ = -1;
        resizeDelta_ = 0;
        resizeMoved_ = false;
        dragging_ = false;
        cancelled = true;
    }
    const bool wasLive = std::exchange(live_, false);
    if (wasLive) {
        cancelled_ = false;
        if (panel_.root.cancelMixerDrag)
            panel_.root.cancelMixerDrag();
        if (!alive)
            return true;
    }
    bool stopped = false;
    for (auto *control : {&volume, &pan, static_cast<ValueSlider *>(&delay), &cueVolume}) {
        if (!alive)
            return true;
        stopped = control->cancelValueDrag() || stopped;
    }
    for (std::size_t i = 0; alive && i < sends_.size(); ++i)
        if (auto *knob = dynamic_cast<ValueSlider *>(sends_[i].get()))
            stopped = knob->cancelValueDrag() || stopped;
    if (stopped && alive) {
        cancelled_ = false;
        dragging_ = false;
    }
    if (wasLive && !stopped && alive)
        cancelled_ = true;
    // A removed target cannot receive a release. The caller is already rebuilding
    // this strip, so avoid re-entering frame() with the old send layout.
    if (lostTarget && alive) {
        draggedSendReturn_.reset();
        cancelled_ = false;
        dragging_ = false;
        cueDragging_ = false;
    } else if (wasLive && alive) {
        frame(true);
    }
    return cancelled || wasLive || stopped;
}
bool MixerStrip::keyPressed(const juce::KeyPress &key) {
    if (key == juce::KeyPress::escapeKey && cancelTitleDrag())
        return true;
    // Esc during a drag puts every value back (MX-23).
    if (key == juce::KeyPress::escapeKey) {
        const juce::Component::SafePointer<MixerStrip> alive(this);
        const bool wasLive = std::exchange(live_, false);
        if (wasLive) {
            cancelled_ = false;
            if (panel_.root.cancelMixerDrag)
                panel_.root.cancelMixerDrag();
            if (!alive)
                return true;
        }
        bool stopped = volume.cancelValueDrag() || pan.cancelValueDrag() || delay.cancelValueDrag() ||
                       cueVolume.cancelValueDrag();
        for (auto &send : sends_)
            if (!stopped)
                if (auto *knob = dynamic_cast<ValueSlider *>(send.get()); knob && knob->cancelValueDrag())
                    stopped = true;
        if (stopped)
            cancelled_ = false;
        if (wasLive && !stopped)
            cancelled_ = true;
        if (wasLive && alive)
            frame(true);
        if (wasLive || stopped)
            return true;
    }
    return false;
}
void MixerStrip::followSendAutomation(std::int64_t returnTrack) {
    auto &root = panel_.root;
    if (const auto snapshot = root.current())
        if (const auto *send = findSend(snapshot->sends, track_, returnTrack))
            root.followAutomation(track_, sendTarget(send->id, {}));
}
void MixerStrip::commitVolume() {
    const double db = writtenVolume(volume.getValue());
    if (const auto current = panel_.root.current(); current && panel_.root.overrideLane) {
        const auto *lane = laneOf(*current, "track", track_, "volume");
        // The snapshot rounds dB to float. Near -70 dB the rounding alone
        // can exceed 0.000003 dB, still far below the 0.01 dB fader step.
        if (lane && !lane->overridden &&
            std::abs(panel_.root.automationCurrent(volumeTarget(track_)) - db) <= 1e-5) {
            panel_.root.overrideLane(lane->id);
            return;
        }
    }
    panel_.submit("mixer.setVolume", {{"id", track_}, {"db", db}}, "Change \"Track Volume\"");
}
void MixerStrip::commitPan() {
    const double value = pan.getValue();
    if (const auto current = panel_.root.current(); current && panel_.root.overrideLane) {
        const auto *lane = laneOf(*current, "track", track_, "pan");
        if (lane && !lane->overridden &&
            std::abs(panel_.root.automationCurrent(panTarget(track_)) - value) <= 1e-6) {
            panel_.root.overrideLane(lane->id);
            return;
        }
    }
    panel_.submit("mixer.setPan", {{"id", track_}, {"pan", value}}, "Change \"Track Panning\"");
}
void MixerStrip::commitSend(std::size_t index) {
    // From the CURRENT cell, as every action is (ADR-0201).
    const auto current = panel_.root.current();
    if (!current || index >= sends_.size())
        return;
    const auto track = track_, returnTrack = returns_[index];
    const auto *existing = findSend(current->sends, track, returnTrack);
    const double fallback = std::clamp(sendLevel(existing), kSendFloorDb, kSendTopDb);
    auto edit = setSend(*current, track, returnTrack, sends_[index]->getValue());
    if (!edit.refusal.empty()) {
        // A new row with no routing id left (N39): nothing lands, so the knob goes back to its row's
        // level, fully down without one, and the Status Bar says why.
        sends_[index]->setValue(fallback, juce::dontSendNotification);
        panel_.root.say(edit.refusal);
        return;
    }
    const double sendWritten = sends_[index]->getValue() <= kSendFloorDb
                                   ? kSendSilenceDb
                                   : std::min(sends_[index]->getValue(), kSendTopDb);
    if (edit.ops.empty() ||
        (existing && panel_.root.overrideLane && std::abs(sendWritten - existing->gainDb) <= 1e-9)) {
        if (existing && panel_.root.overrideLane)
            if (const auto *lane = laneOf(*current, "routing", existing->id, "gain_db");
                lane && !lane->overridden) {
                panel_.root.overrideLane(lane->id);
                return;
            }
        if (edit.ops.empty())
            return;
    }
    const auto safe = SafePointer<MixerStrip>(this);
    // A new send first acquires an automation target when its routing row lands.
    const bool followNewSend = !existing && panel_.root.automationMode();
    if (!panel_.root.submitRoutingEdits(std::move(edit.ops))) {
        if (safe && safe->track_ == track && index < safe->sends_.size())
            safe->sends_[index]->setValue(fallback, juce::dontSendNotification);
        return;
    }
    if (safe && followNewSend && safe->track_ == track)
        safe->followSendAutomation(returnTrack);
}
void MixerStrip::enableSend(std::size_t index, bool on) {
    const auto current = panel_.root.current();
    if (!current || index >= sends_.size())
        return;
    auto edit = adi::ui::enableSend(*current, track_, returns_[index], on);
    if (!edit.refusal.empty())
        panel_.root.say(edit.refusal);
    else
        panel_.root.submitRoutingEdits(std::move(edit.ops));
}
void MixerStrip::enableAllSends() {
    const auto current = panel_.root.current();
    if (!current)
        return;
    auto edit = adi::ui::enableAllSends(*current, track_, returns_);
    if (!edit.refusal.empty())
        panel_.root.say(edit.refusal);
    else
        panel_.root.submitRoutingEdits(std::move(edit.ops));
}
namespace {
void unavailableMixerItem(juce::PopupMenu &menu, const char *text, const char *reason, const char *shortcut = "") {
    addUnavailableMenuItem(menu, text, reason, shortcut);
}
void addMixerActions(juce::PopupMenu &menu, AdiRootComponent &root, const AutomationTarget &target,
                     bool changed, std::function<void()> reset, std::function<void()> midiMap = {}) {
    const auto current = root.current();
    const auto *lane = current ? envelopeOf(*current, target).lane : nullptr;
    menu.addSeparator();
    unavailableMixerItem(menu, "Show Modulation Source 1: Clip Envelope", "Mixer controls have no clip modulation source yet.");
    menu.addSeparator();
    if (lane)
        root.addAutomationDeleteItem(menu, target, "Ctrl+Del");
    if (changed) {
        juce::PopupMenu::Item entry("Return to Default");
        entry.shortcutKeyDescription = "Del";
        entry.isEnabled = !root.editStore().readOnly();
        entry.action = std::move(reset);
        menu.addItem(std::move(entry));
    }
    if (lane || changed)
        menu.addSeparator();
    // SC-460 / SC-59 (DF-W85): MIDI Map Mode is active for mixer controls.
    {
        juce::PopupMenu::Item midiEntry("Edit MIDI Map");
        midiEntry.shortcutKeyDescription = "Ctrl+M";
        midiEntry.isEnabled = !root.editStore().readOnly();
        if (midiMap) {
            midiEntry.action = std::move(midiMap);
        } else {
            midiEntry.action = [safe = juce::Component::SafePointer<AdiRootComponent>(&root), target] {
                if (safe)
                    safe->armMidiMap(target);
            };
        }
        menu.addItem(std::move(midiEntry));
    }
    unavailableMixerItem(menu, "Edit Key Map", "Computer keys cannot be mapped to mixer controls yet.", "Ctrl+K");
    menu.addSeparator();
    menu.addItem("Copy Parameter Name", [name = target.paramName] {
        juce::SystemClipboard::copyTextToClipboard(juce::String(name));
    });
    if (lane && lane->overridden)
        root.addReenableAutomation(menu, lane);
}
void addMixerAutomationItems(juce::PopupMenu &menu, AdiRootComponent &root, const AutomationTarget &target,
                             std::int64_t track, bool changed = false) {
    if (menu.getNumItems() > 0)
        menu.addSeparator();
    const auto safe = juce::Component::SafePointer<AdiRootComponent>(&root);
    menu.addItem("Show Automation", [safe, track, target] {
        if (safe)
            safe->showAutomation(track, target);
    });
    const auto reset = [safe, track, target] {
        const auto current = safe ? safe->current() : nullptr;
        if (!current || !current->findTrack(track)) return;
        const auto *lane = laneOf(*current, target.ownerKind, target.ownerId, target.paramRef);
        // Session refresh overrides changed baselines. An unchanged default
        // needs the same override without putting a redundant edit in Undo.
        const bool send = target.ownerKind == "routing";
        if (safe->automationCurrent(target) == (send ? kSendSilenceDb : 0.)) {
            if (lane && safe->overrideLane) safe->overrideLane(lane->id);
        } else if (send) {
            for (const auto &route : current->sends)
                if (route && route->id == target.ownerId && route->sourceId == track) {
                    safe->submitEdits(setSend(*current, track, route->destinationId, kSendFloorDb).ops);
                    return;
                }
        } else if (target.paramRef == "mute") {
            const auto laneId = lane ? std::optional<std::int64_t>(lane->id) : std::nullopt;
            if (!safe->submitEdit("track.setMute", {{"id", track}, {"muted", false}}, "Activate Track"))
                return;
            if (safe && laneId && safe->overrideLane)
                if (const auto after = safe->current())
                    if (const auto *afterLane = after->findAutomationLane(*laneId);
                        afterLane && !afterLane->overridden)
                        safe->overrideLane(*laneId);
        } else if (target.paramRef == "pan")
            safe->submitEdit("mixer.setPan", {{"id", track}, {"pan", 0.}}, "Change \"Track Panning\"");
        else
            safe->submitEdit("mixer.setVolume", {{"id", track}, {"db", 0.}}, "Change Track Volume");
    };
    menu.addItem("Show Automation In New Lane", !root.editStore().readOnly(), false, [safe, track, target] {
        if (safe)
            safe->addAutomationLane(track, target);
    });
    addMixerActions(menu, root, target, changed, reset);
}
void showSendAutomation(AdiRootComponent &root, std::int64_t track, std::int64_t destination, bool newLane) {
    const auto current = root.current();
    if (!current || !current->findTrack(track))
        return;
    // The popup can stay open as strips are recycled or a return is moved.
    std::vector<std::int64_t> returns;
    returnsFor(current->tracks, track, returns);
    const auto found = std::find(returns.begin(), returns.end(), destination);
    if (found == returns.end())
        return;
    if (const auto *route = findSend(current->sends, track, destination);
        route && !root.checkSendPaths({route->id}))
        return;
    auto preparation = prepareSendAutomation(*current, track, destination);
    if (!preparation.refusal.empty()) {
        root.say(std::move(preparation.refusal));
        return;
    }
    // The silent route and its visible lane belong to the same Undo step.
    if (newLane && !preparation.ops.empty()) {
        const auto route = preparation.ops.front().payload.at("id").get<std::int64_t>();
        auto lane = automationLaneSpec(sendTarget(route, current->tracks, destination), kSendSilenceDb,
                                       RowIds(root.editStore().db()).next("automation_lanes"), true);
        lane.visible = true;
        preparation.ops.push_back(automation::createLane(lane));
        preparation.ops.front().label = "Add Automation Lane";
    }
    if (!root.submitRoutingEdits(std::move(preparation.ops)))
        return;
    if (const auto snapshot = root.current())
        if (const auto *send = findSend(snapshot->sends, track, destination)) {
            if (newLane)
                root.addAutomationLane(track, sendTarget(send->id, {}));
            else
                root.showAutomation(track, sendTarget(send->id, {}));
        }
}
void armSendMidiMap(AdiRootComponent &root, std::int64_t track, std::int64_t destination) {
    const auto current = root.current();
    if (!current || !current->findTrack(track))
        return;
    std::vector<std::int64_t> returns;
    returnsFor(current->tracks, track, returns);
    if (std::find(returns.begin(), returns.end(), destination) == returns.end())
        return;
    if (const auto *existing = findSend(current->sends, track, destination)) {
        if (root.checkSendPaths({existing->id}))
            root.armMidiMap(sendTarget(existing->id, current->tracks, destination));
        return;
    }
    auto preparation = prepareSendAutomation(*current, track, destination);
    if (!preparation.refusal.empty()) {
        root.say(std::move(preparation.refusal));
        return;
    }
    if (!root.submitRoutingEdits(std::move(preparation.ops)))
        return;
    if (const auto snapshot = root.current())
        if (const auto *send = findSend(snapshot->sends, track, destination))
            root.armMidiMap(sendTarget(send->id, snapshot->tracks, destination));
}
} // namespace
juce::PopupMenu MixerStrip::sendMenuItems(std::size_t index) {
    juce::PopupMenu m;
    const auto current = panel_.root.current();
    if (!current || index >= sends_.size() || index >= returns_.size())
        return m;
    const auto id = track_;
    const auto destination = returns_[index];
    const auto *strip = current->findTrack(id);
    if (!strip)
        return m;
    const auto *send = findSend(current->sends, id, destination);
    const bool on = adi::ui::sendOn(*strip, send);
    const bool writable = !panel_.root.editStore().readOnly();
    const SafePointer<MixerStrip> safe(this);
    // Check the destination again when a popup outlives a return reorder.
    const auto valid = [safe, id, index, destination] {
        return safe && safe->track_ == id && index < safe->returns_.size() && safe->returns_[index] == destination;
    };
    m.addItem(on ? "Disable Send" : "Enable Send", writable, false, [safe, valid, index, on] {
        if (valid())
            safe->enableSend(index, !on);
    });
    m.addItem(on ? "Disable All Sends" : "Enable All Sends", writable, false, [safe, valid, id, on] {
        if (!valid())
            return;
        auto &root = safe->panel_.root;
        if (const auto snapshot = root.current()) {
            std::vector<std::int64_t> destinations;
            returnsFor(snapshot->tracks, id, destinations);
            auto edit = adi::ui::enableAllSends(*snapshot, id, destinations, !on);
            if (edit.refusal.empty())
                root.submitRoutingEdits(std::move(edit.ops));
            else
                root.say(std::move(edit.refusal));
        }
    });
    if (send) {
        addMixerAutomationItems(m, panel_.root, sendTarget(send->id, current->tracks, destination), id,
                                sends_[index]->getValue() > kSendFloorDb);
    } else {
        m.addSeparator();
        for (const bool newLane : {false, true})
            m.addItem(newLane ? "Show Automation In New Lane" : "Show Automation", writable, false,
                      [owner = SafePointer<AdiRootComponent>(&panel_.root), id, destination, newLane] {
                          if (owner)
                              showSendAutomation(*owner, id, destination, newLane);
                      });
        addMixerActions(m, panel_.root, sendTarget(0, current->tracks, destination), false, {},
                        [owner = SafePointer<AdiRootComponent>(&panel_.root), id, destination] {
                            if (owner)
                                armSendMidiMap(*owner, id, destination);
                        });
    }
    // ADI's per-send taps follow the measured control groups (ADR-0245 d10).
    m.addSeparator();
    const auto tap = adi::ui::sendTap(*current, id, destination);
    for (const auto &place : {std::pair{"Pre FX", IndividualSendTap::PreFx},
                              std::pair{"Post FX", IndividualSendTap::PostFx},
                              std::pair{"Post Mixer", IndividualSendTap::PostMixer}}) {
        const IndividualSendTap which = place.second;
        m.addItem(place.first, writable, tap == which, [safe, valid, index, which] {
            if (valid())
                safe->chooseSendTap(index, which);
        });
    }
    return m;
}
void MixerStrip::sendMenu(std::size_t index) {
    auto menu = sendMenuItems(index);
    if (menu.getNumItems() > 0)
        panel_.showContextMenu(std::move(menu), juce::PopupMenu::Options{}.withTargetComponent(sends_[index].get()));
}
void MixerStrip::chooseSendTap(std::size_t index, IndividualSendTap tap) {
    // From the CURRENT cell (ADR-0201), as every send edit.
    const auto current = panel_.root.current();
    if (!current || index >= returns_.size())
        return;
    auto edit = adi::ui::setSendTap(*current, track_, returns_[index], tap);
    if (!edit.refusal.empty()) {
        panel_.root.say(edit.refusal);
        return;
    }
    if (!edit.ops.empty())
        panel_.root.submitEdits(std::move(edit.ops));
}
juce::PopupMenu MixerStrip::soloMenu() {
    // Live's Solo button menu (manual 18.6): Solo in Place, ticked from the project's one field, on
    // by default (the engine's #412 default; Live's factory default is unmeasured, F-02 NOT RUN);
    // the Options menu's entry reads the same field, so the two agree. The pick is the root's one
    // toggle, read at pick time from the CURRENT cell: the other menu, or the Mix View's own
    // window, may have thrown the field while this menu was open, and the pick is never a no-op.
    juce::PopupMenu m;
    m.addItem("Solo in Place", true, panel_.root.reader().soloInPlace(), [safe = SafePointer<MixerStrip>(this)] {
        if (safe)
            safe->panel_.root.toggleSoloInPlace();
    });
    return m;
}
void MixerMenuButton::mouseDown(const juce::MouseEvent &e) {
    PrimaryMouseControl::mouseDown(e);
    if (e.mods.isPopupMenu() && onMenu)
        onMenu();
}
juce::PopupMenu MixerStrip::activatorMenuItems() {
    juce::PopupMenu m;
    if (kind_ == "master")
        return m;
    const auto current = panel_.root.current();
    const auto *strip = current ? current->findTrack(track_) : nullptr;
    if (!strip)
        return m;
    const auto target = activatorTarget(track_);
    const auto followed = followedLane(*current, "track", track_, "mute", panel_.root.timelineTick());
    const bool changed = strip->muted || (followed.value && *followed.value != 0.);
    addMixerAutomationItems(m, panel_.root, target, track_, changed);
    return m;
}
juce::PopupMenu MixerStrip::panMenuItems() {
    juce::PopupMenu m;
    const auto current = panel_.root.current();
    const auto *strip = current ? current->findTrack(track_) : nullptr;
    if (!strip)
        return m;
    const bool split = strip->panMode == "split";
    const char *modeLabel = split ? "Select Stereo Pan Mode" : "Select Split Stereo Pan Mode";
    m.addItem(modeLabel, !panel_.root.editStore().readOnly(), false,
              [safe = SafePointer<AdiRootComponent>(&panel_.root), id = track_, split, modeLabel] {
                  if (!safe)
                      return;
                  const auto snapshot = safe->current();
                  if (snapshot && snapshot->findTrack(id))
                      safe->submitEdit("mixer.setPanMode", {{"id", id}, {"mode", split ? "stereo" : "split"}},
                                       modeLabel);
              });
    addMixerAutomationItems(m, panel_.root, panTarget(track_), track_, pan.getValue() != 0.);
    return m;
}
void MixerStrip::panMenu() {
    panel_.showContextMenu(panMenuItems(), juce::PopupMenu::Options{}.withTargetComponent(&pan));
}
juce::PopupMenu MixerStrip::volumeMenuItems() {
    juce::PopupMenu m;
    if (const auto current = panel_.root.current(); current && current->findTrack(track_))
        addMixerAutomationItems(m, panel_.root, volumeTarget(track_), track_, std::abs(volume.getValue()) > .001);
    return m;
}
void MixerStrip::volumeMenu() {
    panel_.showContextMenu(volumeMenuItems(), juce::PopupMenu::Options{}.withTargetComponent(&volume));
}
MixerPanel::MixerPanel(AdiRootComponent &r, bool vertical) : root(r), vertical_(vertical) {
    setWantsKeyboardFocus(vertical_);
    setMouseClickGrabsKeyboardFocus(false);
}
bool MixerPanel::keyPressed(const juce::KeyPress &key) {
    // The panel keeps focus while scrolling can recycle or hide the source strip.
    if (key != juce::KeyPress::escapeKey)
        return false;
    return std::any_of(strips_.begin(), strips_.end(), [](const auto &strip) { return strip->cancelTitleDrag(); });
}
void MixerPanel::cancelDrags() {
    const juce::Component::SafePointer<MixerPanel> alive(this);
    for (std::size_t i = 0; alive && i < strips_.size(); ++i)
        strips_[i]->cancelDrags();
    for (std::size_t i = 0; alive && i < chains_.size(); ++i)
        chains_[i]->cancelDrags();
}
bool MixerPanel::submit(const std::string &op, Payload payload, const char *label) {
    return root.submitEdit(op, std::move(payload), label);
}
void MixerPanel::resized() { place(); }
void MixerPanel::resolveMeters() {
    for (auto &s : strips_)
        s->resolveMeter();
    if (vertical_ && !chains_.empty()) placeColumns();
}
bool MixerPanel::focusTrack(std::int64_t track) {
    if (const auto rows = root.arrangement.geometry.rows(root.reader()); rows.find(track) < rows.size())
        reveal(rows.find(track));
    MixerStrip *target = nullptr;
    for (auto &s : strips_)
        if (s->isVisible() && (target == nullptr || s->track() == track))
            target = s.get();
    if (target == nullptr)
        return false;
    focusIfShowing(target->active);
    return true;
}
void MixerPanel::reveal(std::size_t index) {
    auto &geometry = root.arrangement.geometry;
    const auto tracks = geometry.rows(root.reader());
    if (index >= tracks.size())
        return;
    if (vertical_) {
        // Its column: the tracks the project view shows before it.
        int column = 0;
        for (std::size_t i = 0; i < index; ++i)
            if (geometry.inView(tracks[i].track->id))
                column += 1 + static_cast<int>(expanded(*tracks[i].track).size());
        const int left = column * kStripWidth;
        if (left < scrollX_)
            scrollX_ = left;
        else if (left + kStripWidth > scrollX_ + getWidth())
            scrollX_ = left + kStripWidth - getWidth();
        placeColumns();
        return;
    }
    // The returns and Main stand at the foot, always in sight.
    const auto foot = geometry.footStart(tracks);
    if (index >= foot)
        return;
    int top = 0;
    for (std::size_t i = 0; i < index; ++i)
        top += geometry.rowHeight(*tracks[i].track);
    const int bottom = top + geometry.heightFor(tracks[index].track->id);
    const int view = std::max(0, geometry.footTop(root.reader()));
    if (top >= geometry.scrollY && bottom <= geometry.scrollY + view)
        return;
    geometry.scrollY = top < geometry.scrollY ? top : std::min(top, bottom - view);
    root.arrangement.changed();
    place();
}
bool MixerPanel::focusNeighbour(bool next) {
    // Which strip and which of its switches has the focus.
    const auto *focused = getCurrentlyFocusedComponent();
    const MixerStrip *from = nullptr;
    std::size_t slot = 0;
    for (const auto &s : strips_) {
        const auto switches = s->switches();
        if (const auto at = std::find(switches.begin(), switches.end(), focused);
            s->isVisible() && at != switches.end()) {
            from = s.get();
            slot = static_cast<std::size_t>(at - switches.begin());
            break;
        }
    }
    if (from == nullptr)
        return false;
    // The same switch on the track before or after; out of view, it is brought into view
    // first, as Live's.
    const auto &geometry = root.arrangement.geometry;
    const auto tracks = geometry.rows(root.reader());
    // The next or previous track this panel shows (the Mixer View keeps what a folded group
    // holds); at either end the focus stays.
    // Main has no activator, Solo or Arm, as Live's: the focus passes it by.
    auto showing = [this, &geometry, slot](const engine::TrackNode *t) {
        return (vertical_ ? geometry.inView(t->id) : geometry.shown(t->id)) && t->kind != "master" &&
               !(t->kind == "group" && slot == 2);
    };
    const auto i = tracks.find(from->track());
    if (i == tracks.size())
        return true;
    std::size_t to = tracks.size();
    if (next) {
        for (std::size_t j = i + 1; j < tracks.size() && to == tracks.size(); ++j)
            if (showing(tracks[j].track))
                to = j;
    } else {
        for (std::size_t j = i; j-- > 0 && to == tracks.size();)
            if (showing(tracks[j].track))
                to = j;
    }
    if (to == tracks.size())
        return true;
    reveal(to);
    for (const auto &other : strips_)
        if (other->isVisible() && other->track() == tracks[to].track->id)
            focusIfShowing(*other->switches()[slot]);
    return true;
}
MixerPanel::ColumnSections MixerPanel::columnSections(int height) const noexcept {
    const auto &state = root.state();
    ColumnSections sections;
    // The strips share one geometry. Give In/Out and Track Delay their room first, then fit as
    // many send slots as possible while leaving the fader and meter their space.
    int room = height - MixerStrip::kMixerTop - MixerStrip::kMixerRoom;
    if (state.performanceImpact && room >= MixerStrip::kImpactHeight) {
        sections.impact = MixerStrip::kImpactHeight;
        room -= sections.impact;
    }
    if (state.mixerInOut && room >= MixerStrip::kInOutHeight) {
        sections.inOut = MixerStrip::kInOutHeight;
        room -= sections.inOut;
    }
    if (state.mixerTrackOptions && room >= MixerStrip::kDelayHeight) {
        sections.trackDelay = MixerStrip::kDelayHeight;
        room -= sections.trackDelay;
    }
    if (state.mixerSends && room > MixerStrip::kSendPadding) {
        const auto capacity = static_cast<std::size_t>((room - MixerStrip::kSendPadding) / MixerStrip::kSendPitch);
        sections.sends = std::min(sendReturns_.size(), capacity);
    }
    return sections;
}
std::size_t MixerPanel::firstSend(std::size_t shown) const noexcept {
    return shown > 0 && shown < sendReturns_.size() ? std::min(sendOffset_, sendReturns_.size() - shown) : 0;
}
// Live 12, manual 24.6. The row belongs to the chain even when several
// chains share a Receive note. Play and Choke are absent for All Notes.
struct RackMixerStrip::DrumIO {
    RackMixerStrip &owner;
    juce::TextButton preview{">"};
    juce::ComboBox receive, choke;
    ValueSlider play;
    rack::DrumMapping mapping;
    std::uint64_t generation = 0;
    bool updating = false;

    explicit DrumIO(RackMixerStrip &strip) : owner(strip) {
        preview.setTitle("Preview");
        preview.setTooltip("Preview the chain's Receive note.");
        preview.getProperties().set("live.small", true);
        receive.setTitle("Receive");
        receive.setTooltip("Choose the note that triggers this chain.");
        play.setTitle("Play");
        play.setTooltip("Choose the pitch sent to the instrument.");
        choke.setTitle("Choke");
        choke.setTooltip("Chains in a choke group silence each other.");
        receive.addItem("All Notes", 129);
        for (int key = 127; key >= 0; --key) {
            auto label = juce::String(noteName(key)) + " (" + juce::String(key) + ")";
            if (const auto *gm = juce::MidiMessage::getRhythmInstrumentName(key); gm && *gm)
                label += " " + juce::String(gm);
            receive.addItem(label, key+1);
        }
        setSliderRange(play, 0., 127., 1.);
        play.setTextBoxStyle(juce::Slider::TextBoxLeft, true, 40, 16);
        play.setSliderStyle(juce::Slider::LinearBar);
        play.textFromValueFunction = [](double v) { return juce::String(noteName(static_cast<int>(v))); };
        choke.addItem("None", 1);
        for (int group = 1; group <= 16; ++group) choke.addItem(juce::String(group), group+1);
        owner.addAndMakeVisible(preview);
        owner.addAndMakeVisible(receive);
        owner.addAndMakeVisible(play);
        owner.addAndMakeVisible(choke);
        receive.onChange = [this] {
            if (updating || !receive.isEnabled()) return;
            auto next = mapping;
            if (receive.getSelectedId()==129) next = {};
            else next.receive = receive.getSelectedId()-1;
            write(next, "Change Receive Note");
        };
        play.commitOnRelease([this] {
            if (updating || !play.isEnabled()) return;
            auto next = mapping;
            next.play = static_cast<int>(play.getValue());
            write(next, "Change Play Note");
        });
        choke.onChange = [this] {
            if (updating || !choke.isEnabled()) return;
            auto next = mapping;
            if (choke.getSelectedId()==1) next.choke.reset();
            else next.choke = choke.getSelectedId()-1;
            write(next, "Change Choke Group");
        };
        preview.onClick = [this] {
            auto &root = owner.panel_.root;
            if (generation == root.projectViewGeneration() && root.previewMidiNote)
                root.previewMidiNote(owner.track_, static_cast<int>(mapping.receive.value_or(60)), 100, false);
        };
    }
    void show(const rack::DrumMapping &next, bool editable) {
        const juce::ScopedValueSetter<bool> binding(updating, true);
        mapping = next;
        generation = owner.panel_.root.projectViewGeneration();
        receive.setSelectedId(static_cast<int>(mapping.receive.value_or(128))+1, juce::dontSendNotification);
        if (!play.isValueDragging())
            play.setValue(static_cast<double>(mapping.play.value_or(mapping.receive.value_or(60))), juce::dontSendNotification);
        choke.setSelectedId(static_cast<int>(mapping.choke.value_or(0))+1, juce::dontSendNotification);
        receive.setEnabled(editable);
        play.setEnabled(editable && mapping.receive.has_value());
        choke.setEnabled(editable && mapping.receive.has_value());
    }
    void write(const rack::DrumMapping &next, const char *label) {
        if (mapping==next || generation!=owner.panel_.root.projectViewGeneration()) return;
        Payload payload{{"id",owner.chain_}};
        if (next.receive) payload["receive"] = *next.receive;
        if (next.play) payload["play"] = *next.play;
        if (next.choke) payload["choke"] = *next.choke;
        const juce::Component::SafePointer<RackMixerStrip> safe(&owner);
        if (!owner.panel_.submit("chain.setDrum", std::move(payload), label) && safe && safe->drumIO_.get()==this)
            show(mapping, receive.isEnabled());
    }
    void layout(juce::Rectangle<int> line) {
        choke.setBounds(line.removeFromRight(52).reduced(1,0));
        play.setBounds(line.removeFromRight(40).reduced(1,0));
        preview.setBounds(line.removeFromLeft(18).reduced(1,0));
        receive.setBounds(line.reduced(1,0));
    }
};
struct RackMixerStrip::DrumRoutes {
    RackMixerStrip &owner;
    struct Send {
        ValueSlider level;
        std::int64_t id = 0, target = 0;
    };
    std::vector<std::unique_ptr<Send>> controls;
    juce::ComboBox output;
    std::vector<std::int64_t> destinations;
    std::int64_t route = 0;
    std::uint64_t generation = 0;
    bool updating = false;

    explicit DrumRoutes(RackMixerStrip &strip) : owner(strip) {
        output.setTitle("Audio To");
        output.setTooltip("Route this chain to the rack output or a return track.");
        output.onChange = [this] {
            const int i = output.getSelectedItemIndex();
            if (!updating && output.isEnabled() && i>=0 && i<static_cast<int>(destinations.size()))
                write(route, destinations[static_cast<std::size_t>(i)], 0., true);
        };
        owner.addChildComponent(output);
    }
    void write(std::int64_t id, std::int64_t target, double db, bool song) {
        auto &root = owner.panel_.root;
        if (updating || generation!=root.projectViewGeneration() || (!target && !id)) return;
        Payload p{{"id",id ? id : RowIds(root.editStore().db()).next("rack_chain_sends")}};
        if (target) {
            p["chain"] = owner.chain_;
            p[song ? "returnTrack" : "returnChain"] = target;
            p["db"] = db;
        }
        owner.panel_.submit("chain.setDrumSend", std::move(p), song ? "Route Drum Return" : "Change Drum Send");
    }
    void show(const DevicePanelData &rackData, bool editable) {
        const juce::ScopedValueSetter<bool> binding(updating, true);
        const auto &root = owner.panel_.root;
        generation = root.projectViewGeneration();
        const auto &chains = rackData.rackChains;
        const auto source = std::ranges::find(chains, owner.chain_, &DevicePanelData::RackChain::id);
        output.setVisible(source!=chains.end() && source->isReturn);
        if (source==chains.end()) { controls.clear(); return; }
        if (source->isReturn) {
            controls.clear();
            output.clear(juce::dontSendNotification);
            output.addItem("Rack Output",1);
            destinations = {0};
            std::vector<std::int64_t> eligible;
            returnsFor(root.reader().tracks(), owner.track_, eligible);
            for (const auto id : eligible) {
                const auto *track = root.reader().findTrack(id);
                if (!track) continue;
                destinations.push_back(track->id);
                output.addItem(track->name.empty() ? juce::String("Return") : juce::String::fromUTF8(track->name.c_str()),
                               static_cast<int>(destinations.size()));
            }
            route = source->sends.empty() ? 0 : source->sends.front().id;
            const auto target = route ? source->sends.front().returnTrack.value_or(0) : 0;
            const auto selected = std::ranges::find(destinations, target);
            output.setSelectedItemIndex(selected == destinations.end() ? 0 : static_cast<int>(selected - destinations.begin()),
                                        juce::dontSendNotification);
            output.setEnabled(editable);
            return;
        }
        std::size_t i = 0;
        for (const auto &dest : chains) {
            if (!dest.isReturn || i>=6) continue;
            if (i==controls.size()) {
                auto &send = *controls.emplace_back(std::make_unique<Send>());
                send.level.setTitle("Send " + juce::String::charToString(static_cast<juce::juce_wchar>('A'+i)));
                setSliderRange(send.level, -150., 6., .1);
                send.level.setTextBoxStyle(juce::Slider::TextBoxLeft, true, kSendWidth-2, 16);
                send.level.textFromValueFunction = [](double v) {
                    return v<=-150. ? juce::String("-inf") : juce::String(v,1);
                };
                send.level.setSliderStyle(juce::Slider::LinearBar);
                send.level.commitOnRelease([this, &send] {
                    if (!send.level.isEnabled()) return;
                    const double db = send.level.getValue();
                    write(send.id, db<=-150. ? 0 : send.target, db, false);
                });
                owner.addAndMakeVisible(send.level);
            }
            auto &send = *controls[i++];
            const auto saved = std::ranges::find_if(source->sends, [&](const auto &s) { return s.returnChain==dest.id; });
            send.id = saved==source->sends.end() ? 0 : saved->id;
            send.target = dest.id;
            send.level.setEnabled(editable);
            send.level.setTooltip(send.level.getTitle() + "  " + juce::String(dest.name) + " (dB)");
            if (!send.level.isMouseButtonDown() && !send.level.isValueDragging())
                send.level.setValue(send.id ? saved->gainDb : -150., juce::dontSendNotification);
        }
        controls.resize(i);
    }
    void layout(juce::Rectangle<int> &line) {
        if (output.isVisible()) output.setBounds(line.removeFromRight(kOutputWidth).reduced(1,0));
        for (auto i = controls.rbegin(); i!=controls.rend(); ++i)
            (*i)->level.setBounds(line.removeFromRight(kSendWidth).reduced(1,0));
    }
};
bool RackMixerStrip::isInterestedInDragSource(const SourceDetails &details) {
    return drumRoutes_ && drumRoutes_->output.isVisible() && drumRoutes_->output.isEnabled() &&
           drumRoutes_->generation==panel_.root.projectViewGeneration() && panel_.root.loadDrumDevice &&
           panel_.root.browser.acceptsDeviceDrop(details);
}
void RackMixerStrip::itemDropped(const SourceDetails &details) {
    if (isInterestedInDragSource(details)) panel_.root.browser.dropOnDrum(details,{track_,rack_,-1,chain_});
}
RackMixerStrip::~RackMixerStrip() = default;
RackMixerStrip::RackMixerStrip(MixerPanel &panel, bool compact) : panel_(panel), compact_(compact) {
    setInterceptsMouseClicks(!compact_, true);
    setWantsKeyboardFocus(true);
    setMouseClickGrabsKeyboardFocus(false);
    configureMixValues(volume, pan, !compact_);
    volume.setTitle("Chain Volume");
    pan.setTitle("Chain Panning");
    for (auto *control : {&volume, &pan}) {
        addAndMakeVisible(*control);
        control->applyInputSettings(panel_.root.commandSettings());
        const auto write = [this, control] {
            if (!control->isEnabled() || !chain_) return;
            if (control == &volume)
                panel_.submit("chain.setVolume", {{"id", chain_}, {"db", writtenVolume(volume.getValue())}},
                              "Change Chain Volume");
            else
                panel_.submit("chain.setPan", {{"id", chain_}, {"pan", pan.getValue()}}, "Change Chain Panning");
        };
        control->onDragStart = [this, control] {
            dragging_ = true;
            live_ = cancelled_ = false;
            origin_ = control->getValue();
            if (!control->isDiscreteEdit()) focusIfShowing(*this);
            auto &root = panel_.root;
            if (control->isDiscreteEdit() || !root.beginMixerDrag || !root.mixerDrag || !root.endMixerDrag) return;
            const bool level = control == &volume;
            const auto kind = level ? gesture::ScalarKind::ChainVolume : gesture::ScalarKind::ChainPan;
            const auto domain = level ? gesture::ScalarControlDomain{kFloorDb, kTopDb, kSilenceDb}
                                      : gesture::ScalarControlDomain{-1, 1, std::nullopt};
            live_ = root.beginMixerDrag({kind, chain_, {}, domain}, std::nullopt,
                                        level ? "Change Chain Volume" : "Change Chain Panning");
        };
        control->onDragEnd = [this, control, write] {
            dragging_ = false;
            if (control->isCancellingDrag()) return;
            if (std::exchange(cancelled_, false))
                control->setValue(origin_, juce::dontSendNotification);
            else if (std::exchange(live_, false))
                panel_.root.endMixerDrag();
            else if (control->isDiscreteEdit() || origin_ != control->getValue())
                write();
        };
        control->onValueChange = [this, control, write] {
            if (live_) panel_.root.mixerDrag(control->getValue());
            else if (!dragging_) write();
        };
    }
    active.setTitle("Chain Activator");
    active.setTooltip("Turn this chain on or off.");
    active.getProperties().set(kButtonLit, kAccentButtonLit);
    active.onClick = [this] {
        panel_.submit("chain.setMute", {{"id", chain_}, {"muted", active.getToggleState()}}, "Toggle Chain Activator");
    };
    solo.setTitle("Solo Chain");
    solo.setTooltip("Solo this chain in its rack.");
    solo.setColour(juce::TextButton::buttonOnColourId, look::value);
    solo.getProperties().set(kButtonLit, kValueButtonLit);
    solo.onClick = [this] {
        panel_.submit("chain.setSolo", {{"id", chain_}, {"soloed", !solo.getToggleState()}}, "Solo Chain");
    };
    addAndMakeVisible(active);
    addAndMakeVisible(solo);
    configureRackFold(fold_);
    addChildComponent(fold_);
    fold_.onClick = [this] { panel_.toggleRack(track_, chain_); };
}
namespace {
// A drag carries identities rather than a reference to a recycled row or mixer column.
struct RackChainDrag final : juce::ReferenceCountedObject {
    juce::Component::SafePointer<MixerPanel> mixer;
    std::uint64_t generation;
    std::int64_t track, rack, chain;
    bool fromMixer;
    RackChainDrag(MixerPanel &panel, std::int64_t t, std::int64_t r, std::int64_t c, bool source)
        : mixer(&panel), generation(panel.root.projectViewGeneration()), track(t), rack(r), chain(c),
          fromMixer(source) {}
};
} // namespace
juce::var RackMixerStrip::dragDescription() const {
    if (!chain_ || !active.isEnabled()) return {};
    return juce::var(new RackChainDrag(panel_, track_, rack_, chain_, !compact_));
}
void RackMixerStrip::mouseDown(const juce::MouseEvent &e) {
    titleDrag_ = juce::var{};
    if (!compact_ && e.mods.isLeftButtonDown() && !e.mods.isPopupMenu() && e.y < MixerStrip::kTitleHeight)
        titleDrag_ = dragDescription();
}
void RackMixerStrip::mouseDrag(const juce::MouseEvent &e) {
    if (titleDrag_.isVoid() || !e.mods.isLeftButtonDown() || e.getDistanceFromDragStart() < 4) return;
    if (auto *container = juce::DragAndDropContainer::findParentDragContainerFor(this))
        container->startDragging(std::exchange(titleDrag_, juce::var{}), this, juce::ScaledImage{}, false, nullptr,
                                 &e.source);
}
bool RackMixerStrip::cancelDrags(bool lostTarget) {
    const juce::Component::SafePointer<RackMixerStrip> alive(this);
    const bool hadTitle = !titleDrag_.isVoid();
    titleDrag_ = juce::var{};
    const bool wasLive = std::exchange(live_, false);
    if (wasLive) {
        cancelled_ = false;
        if (panel_.root.cancelMixerDrag)
            panel_.root.cancelMixerDrag();
        if (!alive)
            return true;
    }
    bool stopped = volume.cancelValueDrag();
    if (alive)
        stopped = pan.cancelValueDrag() || stopped;
    if (alive && drumIO_)
        stopped = drumIO_->play.cancelValueDrag() || stopped;
    if (alive && drumRoutes_)
        for (std::size_t i = 0; alive && drumRoutes_ && i < drumRoutes_->controls.size(); ++i)
            stopped = drumRoutes_->controls[i]->level.cancelValueDrag() || stopped;
    if (stopped && alive)
        dragging_ = false;
    if (wasLive && !stopped && alive)
        cancelled_ = true;
    if (lostTarget && alive) {
        cancelled_ = false;
        dragging_ = false;
    } else if (wasLive && alive) {
        frame();
    }
    return hadTitle || wasLive || stopped;
}
bool RackMixerStrip::keyPressed(const juce::KeyPress &key) {
    if (key != juce::KeyPress::escapeKey) return false;
    const juce::Component::SafePointer<RackMixerStrip> alive(this);
    const bool wasLive = std::exchange(live_, false);
    if (wasLive) {
        cancelled_ = false;
        if (panel_.root.cancelMixerDrag)
            panel_.root.cancelMixerDrag();
        if (!alive)
            return true;
    }
    const bool stopped = volume.cancelValueDrag() || pan.cancelValueDrag();
    if (wasLive && !stopped)
        cancelled_ = true;
    return wasLive || stopped;
}
void RackMixerStrip::bind(std::int64_t track, const engine::RackChainNode &node, int number, bool foldable,
                          bool showDrumIO, const DevicePanelData *routing) {
    if (chain_ != node.id && dragging()) return;
    if (chain_ != node.id || rack_ != node.rack) {
        levels_ = {};
        lastFrame_ = -1;
    }
    track_ = track;
    chain_ = node.id;
    rack_ = node.rack;
    name_ = node.name.empty() ? "Chain " + juce::String(number) : juce::String::fromUTF8(node.name.c_str());
    const auto *owner = panel_.root.reader().findTrack(track_);
    const bool editable = owner && !owner->frozen && !owner->frozenByGroup;
    if (compact_ && showDrumIO && node.drum && !node.drum->isReturn) {
        if (!drumIO_) drumIO_ = std::make_unique<DrumIO>(*this);
        drumIO_->show(*node.drum, editable);
    } else {
        drumIO_.reset();
    }
    if (compact_ && routing && node.drum) {
        if (!drumRoutes_) drumRoutes_ = std::make_unique<DrumRoutes>(*this);
        drumRoutes_->show(*routing, editable);
    } else {
        drumRoutes_.reset();
    }
    active.setEnabled(editable);
    solo.setEnabled(editable);
    active.setButtonText(juce::String(number));
    active.setToggleState(!node.muted, juce::dontSendNotification);
    solo.setToggleState(node.soloed, juce::dontSendNotification);
    volume.setEnabled(editable && node.mixAvailable);
    pan.setEnabled(editable && node.mixAvailable);
    volume.setTooltip(node.mixAvailable ? "Adjust this chain's output level." : "Chain volume requires format 1.43.");
    pan.setTooltip(node.mixAvailable ? "Pan this chain." : "Chain panning requires format 1.43.");
    if (!dragging_) {
        volume.setValue(node.volumeDb, juce::dontSendNotification);
        pan.setValue(node.pan, juce::dontSendNotification);
    }
    showRackFold(fold_, !compact_ && foldable, panel_.root.state().rackMixerChains.contains(chain_));
    meter_ = !compact_ && panel_.rackMeter ? panel_.rackMeter(rack_, chain_) : nullptr;
    resized();
    repaint();
}
void RackMixerStrip::frame(MixerPeakFrame *peaks) {
    const double now = panel_.clock ? panel_.clock() : juce::Time::getMillisecondCounterHiRes() / 1000.;
    const bool first = lastFrame_ < 0;
    if (MixerStrip::updateLevels(levels_, meter_, MixerPeakFrame::read(peaks, meter_), now, first ? 0. : std::max(0., now - lastFrame_), first))
        repaint(meterArea_);
    lastFrame_ = now;
}
void RackMixerStrip::resized() {
    if (compact_) {
        auto line = getLocalBounds().reduced(2);
        solo.setBounds(line.removeFromRight(18).reduced(1, 0));
        active.setBounds(line.removeFromRight(22).reduced(1, 0));
        pan.setBounds(line.removeFromRight(32).reduced(1, 0));
        volume.setBounds(line.removeFromRight(42).reduced(1, 0));
        if (drumRoutes_) drumRoutes_->layout(line);
        if (drumIO_) drumIO_->layout(line.removeFromRight(kDrumIOWidth));
        return;
    }
    const auto sections = panel_.columnSections(getHeight());
    const int top = MixerStrip::kMixerTop + sections.inOut + MixerStrip::sendsHeight(sections.sends);
    const int bottom = getHeight() - sections.trackDelay - sections.impact;
    meterHeight_ = bottom - top;
    pan.setBounds(15, bottom - 91, 27, 27);
    active.setBounds(18, bottom - 59, 21, 21);
    solo.setBounds(17, bottom - 33, 23, 12);
    const bool tall = panel_.root.mixerViewArea().getHeight() >= MixerPanel::kVolumeFieldHeight;
    if (tall != (volume.getTextBoxPosition() == juce::Slider::TextBoxBelow))
        volume.setTextBoxStyle(tall ? juce::Slider::TextBoxBelow : juce::Slider::NoTextBox,
                               false, tall ? 40 : 0, tall ? 15 : 0);
    meterArea_ = {53, top + 6, 13, std::max(0, meterHeight_ - 10 - (tall ? 15 : 0))};
    constexpr int reach = MixerStrip::kFaderReach;
    volume.setBounds(meterArea_.getX() - 2, meterArea_.getY() - reach, tall ? 40 : 26,
                     meterArea_.getHeight() + reach + (tall ? 15 : reach));
}
void RackMixerStrip::paint(juce::Graphics &g) {
    if (compact_) return;
    g.fillAll(look::panel);
    g.setColour(look::separator);
    g.fillRect(0, 0, 1, getHeight());
    const auto rows = panel_.root.arrangement.geometry.rows(panel_.root.reader());
    const auto index = rows.find(track_);
    if (index < rows.size()) {
        g.setColour(panel_.root.arrangement.colourFor(index).interpolatedWith(look::panel, .25f));
        g.fillRect(1, 0, getWidth() - 1, MixerStrip::kTitleHeight);
    }
    const int inset = fold_.isVisible() ? 18 : 4;
    g.setColour(look::ink);
    g.setFont(look::font(look::fontBody, true));
    g.drawText(name_, inset, 0, getWidth() - inset - 4, MixerStrip::kTitleHeight, juce::Justification::centredLeft);
    MixerStrip::paintLevels(g, meterArea_, levels_, meter_, true, false, meterHeight_);
}
bool MixerPanel::isInterestedInDragSource(const SourceDetails &details) {
    const auto *source = dynamic_cast<RackChainDrag *>(details.description.getObject());
    return vertical_ && extractChain && source && source->mixer.getComponent() == this &&
           source->generation == root.projectViewGeneration();
}
std::optional<MixerPanel::TitleDrop> MixerPanel::chainDropAt(juce::Point<int> at) const {
    if (!getLocalBounds().contains(at)) return {};
    int right = 0;
    for (const auto &strip : strips_)
        if (strip->isVisible()) right = std::max(right, strip->getRight());
    for (const auto &strip : chains_)
        if (strip->isVisible()) right = std::max(right, strip->getRight());
    // Leave a reachable edge when the mixer fills the viewport.
    const int edge = std::min(right, getWidth() - 8);
    if (at.x < edge) return {};
    return TitleDrop{{0, 0}, edge};
}
void MixerPanel::itemDragMove(const SourceDetails &details) {
    if (isInterestedInDragSource(details)) previewTrackDrop(chainDropAt(details.localPosition));
}
void MixerPanel::itemDragExit(const SourceDetails &) { previewTrackDrop({}); }
void MixerPanel::itemDropped(const SourceDetails &details) {
    previewTrackDrop({});
    if (!isInterestedInDragSource(details) || !chainDropAt(details.localPosition)) return;
    const auto &source = *static_cast<RackChainDrag *>(details.description.getObject());
    const auto track = extractChain(source.track, source.rack, source.chain, source.fromMixer);
    if (track <= 0) return;
    auto &selection = root.arrangement.geometry.selection;
    selection.clearMaterial();
    selection.picked.clear();
    selection.toTrack = 0;
    selection.track = track;
    root.arrangement.revealTrack = track;
    root.publishSelection(AdiRootComponent::SelectionOrigin::Arrangement);
    root.arrangement.changed();
}
void MixerPanel::toggleRack(std::int64_t track, std::int64_t chain) {
    auto &open = chain ? root.state().rackMixerChains : root.state().rackMixerTracks;
    const auto id = chain ? chain : track;
    if (!open.erase(id)) open.insert(id);
    root.persist();
    placeColumns();
    repaint();
}
std::vector<MixerPanel::ChainColumn> MixerPanel::expanded(const engine::TrackNode &track) const {
    if (track.rackChains.empty() || !root.state().rackMixerTracks.contains(track.id)) return {};
    std::map<std::int64_t, std::vector<ChainColumn>> children;
    for (const auto &node : track.rackChains) {
        if (!node.inMixer) continue;
        auto &siblings = children[node.parentChain];
        siblings.push_back({&node, static_cast<int>(siblings.size()) + 1, false});
    }
    // Walk depth first without recursing on the user's rack nesting depth.
    std::vector<ChainColumn> columns, pending;
    const auto append = [&](std::int64_t parent) {
        if (const auto it = children.find(parent); it != children.end())
            pending.insert(pending.end(), it->second.rbegin(), it->second.rend());
    };
    append(0);
    while (!pending.empty()) {
        auto column = pending.back();
        pending.pop_back();
        column.foldable = children.contains(column.node->id);
        columns.push_back(column);
        if (column.foldable && root.state().rackMixerChains.contains(column.node->id))
            append(column.node->id);
    }
    return columns;
}
void MixerPanel::placeColumns() {
    // Count all unfolded columns, but realise just the viewport plus a margin (UI-ARCHITECTURE §10).
    const auto &geometry = root.arrangement.geometry;
    const auto tracks = geometry.rows(root.reader());
    // Even an empty std::map allocates its sentinel on MSVC. A frame
    // with no expanded racks needs no temporary tree.
    std::optional<std::map<std::int64_t, std::vector<ChainColumn>>> branches;
    std::size_t count = 0;
    for (const auto t : tracks) {
        if (!geometry.inView(t.track->id)) continue;
        ++count;
        if (t.track->rackChains.empty() || !root.state().rackMixerTracks.contains(t.track->id)) continue;
        if (auto extra = expanded(*t.track); !extra.empty()) {
            count += extra.size();
            if (!branches) branches.emplace();
            branches->emplace(t.track->id, std::move(extra));
        }
    }
    const int total = static_cast<int>(count) * kStripWidth;
    scrollX_ = std::clamp(scrollX_, 0, std::max(0, total - getWidth()));
    const auto first = static_cast<std::size_t>(scrollX_ / kStripWidth);
    const auto end = first + static_cast<std::size_t>(getWidth() / kStripWidth + 2);
    const auto position = [&](juce::Component &strip, std::size_t column) {
        strip.setBounds(static_cast<int>(column) * kStripWidth - scrollX_, 0, kStripWidth, getHeight());
        if (!strip.isVisible()) strip.resized();
        strip.setVisible(true);
    };
    const auto isDragging = [](const auto &strip) { return strip->dragging(); };
    const bool anyStripDragging = std::any_of(strips_.begin(), strips_.end(), isDragging);
    const bool anyChainDragging = std::any_of(chains_.begin(), chains_.end(), isDragging);
    const auto reserveSlot = [&](auto &pool, std::size_t index, bool anyDragging, auto matches, auto make) -> auto & {
        if (index == pool.size()) {
            pool.push_back(make());
            addChildComponent(*pool.back());
        }
        if (anyDragging) {
            const auto firstSlot = std::next(pool.begin(), static_cast<std::ptrdiff_t>(index));
            const auto active = std::find_if(firstSlot, pool.end(), [&](const auto &strip) {
                return strip->dragging() && matches(*strip);
            });
            if (active != pool.end()) {
                std::iter_swap(firstSlot, active);
            } else if ((*firstSlot)->dragging()) {
                const auto available = std::find_if_not(firstSlot, pool.end(), isDragging);
                if (available == pool.end()) {
                    pool.push_back(make());
                    addChildComponent(*pool.back());
                    std::swap(pool[index], pool.back());
                } else {
                    std::iter_swap(firstSlot, available);
                }
            }
        }
        return *pool[index];
    };
    std::size_t n = 0, c = 0, column = 0;
    for (const auto t : tracks) {
        if (column >= end) break;
        const auto id = t.track->id;
        if (!geometry.inView(id)) continue;
        if (column >= first) {
            auto &s = reserveSlot(strips_, n++, anyStripDragging,
                                  [id](const MixerStrip &strip) { return strip.track() == id; },
                                  [this] { return std::make_unique<MixerStrip>(*this); });
            if (s.track() != id && !s.dragging()) s.bind(id);
            const auto &nodes = t.track->rackChains;
            const bool available = std::any_of(nodes.begin(), nodes.end(), [](const auto &node) {
                return node.parentChain == 0 && node.inMixer;
            });
            showRackFold(s.rackFold_, available, branches && branches->contains(id));
            position(s, column);
        }
        ++column;
        if (!branches) continue;
        const auto it = branches->find(id);
        if (it == branches->end()) continue;
        for (const auto &branch : it->second) {
            if (column >= end) break;
            if (column >= first) {
                const auto chainId = branch.node->id;
                auto &s = reserveSlot(chains_, c++, anyChainDragging,
                                      [chainId](const RackMixerStrip &strip) { return strip.chain() == chainId; },
                                      [this] { return std::make_unique<RackMixerStrip>(*this); });
                s.bind(id, *branch.node, branch.number, branch.foldable);
                position(s, column);
            }
            ++column;
        }
    }
    for (; n < strips_.size(); ++n)
        if (strips_[n]->dragging()) strips_[n]->setTopLeftPosition(-kStripWidth * 2, 0);
        else strips_[n]->setVisible(false);
    for (; c < chains_.size(); ++c)
        if (chains_[c]->dragging()) chains_[c]->setTopLeftPosition(-kStripWidth * 2, 0);
        else chains_[c]->setVisible(false);
}
MixerPanel::TitleDrop MixerPanel::trackDropAt(int x, bool movingReturn) const {
    const auto &geometry = root.arrangement.geometry;
    const auto rows = geometry.rows(root.reader());
    const auto foot = geometry.footStart(rows);
    auto at = rows.size();
    int left = -scrollX_, column = left, footX = left, mainX = left;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto &place = rows[i].place;
        if (i == foot)
            footX = column;
        if (place.main)
            mainX = column;
        if (!geometry.inView(place.id))
            continue;
        const int span = (1 + static_cast<int>(expanded(*rows[i].track).size())) * kStripWidth;
        if (x >= column && x < column + span) {
            at = i;
            left = column;
        }
        column += span;
    }
    if (foot == rows.size())
        footX = mainX = column;

    if (movingReturn) {
        if (at == rows.size() || rows[at].place.main)
            return {{0, 0}, mainX};
        const auto &place = rows[at].place;
        if (place.ret) {
            if ((x - left) * 2 < kStripWidth)
                return {{place.parent, place.id}, left};
            const auto next = at + 1;
            const auto before = next < rows.size() && rows[next].place.ret && rows[next].place.parent == place.parent
                                    ? rows[next].place.id : 0;
            return {{place.parent, before}, left + kStripWidth};
        }
        if (const auto group = place.group ? place.id : place.parent)
            return {{group, 0}, left, place.group};
        const auto before = foot < rows.size() && rows[foot].place.ret ? rows[foot].place.id : 0;
        return {{0, before}, footX};
    }

    // Main and the top-level returns start after the last ordinary track.
    if (at >= foot)
        return {{0, 0}, footX};
    const auto &place = rows[at].place;
    const int across = x - left;
    if (place.ret)
        return {{place.parent, 0}, left};
    if (across * (place.group ? 4 : 2) < kStripWidth)
        return {{place.parent, place.id}, left};
    if (place.group) {
        const auto next = at + 1;
        const bool open = root.state().foldedGroups.count(place.id) == 0;
        const bool holds = next < foot && rows[next].place.parent == place.id && !rows[next].place.ret;
        if (open && holds)
            return {{place.id, rows[next].place.id}, left + kStripWidth};
        if (across * 4 < kStripWidth * 3)
            return {{place.id, 0}, left, true};
    }
    // Past this track and its children, before its next sibling if there is one.
    auto next = at + 1;
    int right = left + (1 + static_cast<int>(expanded(*rows[at].track).size())) * kStripWidth;
    while (next < foot && rows[next].place.depth > place.depth) {
        if (geometry.inView(rows[next].place.id))
            right += (1 + static_cast<int>(expanded(*rows[next].track).size())) * kStripWidth;
        ++next;
    }
    const auto before = next < foot && rows[next].place.parent == place.parent ? rows[next].place.id : 0;
    return {{place.parent, before}, right};
}
void MixerPanel::previewTrackDrop(std::optional<TitleDrop> drop) {
    if (!drop && !trackDrop_)
        return;
    trackDrop_ = drop;
    repaint();
}
void MixerPanel::place() {
    if (vertical_) {
        returnsInOrder(root.reader().tracks(), nextSendReturns_);
        const bool returnsChanged = nextSendReturns_ != sendReturns_;
        if (returnsChanged)
            sendReturns_.swap(nextSendReturns_);
        const auto previousOffset = sendOffset_;
        sendOffset_ = firstSend(columnSections(getHeight()).sends);
        if (returnsChanged || sendOffset_ != previousOffset)
            sendWheelFraction_ = 0.f;
        placeColumns();
        if (returnsChanged || sendOffset_ != previousOffset)
            for (auto &strip : strips_)
                if (strip->isVisible()) {
                    strip->resized();
                    strip->repaint();
                }
        return;
    }
    // Realise what is visible and a margin, never a strip per track (UI-ARCHITECTURE
    // §10); rows follow the arrangement's lanes, so the two scroll as one.
    const auto &geometry = root.arrangement.geometry;
    const auto tracks = geometry.rows(root.reader());
    const int bodyTop = root.arrangement.topHeight(); // level with the lanes
    // The returns and Main at the foot, whatever the scroll; a track scrolled under it is out of
    // sight.
    const auto foot = geometry.footStart(tracks);
    const int footY = bodyTop + geometry.footTop(root.reader());
    const int bandEnd = rowsBand().getEnd();
    auto inSight = [&](std::size_t i, int y, int h) {
        return h > 0 && y + h > bodyTop && y < (i < foot ? std::min(footY, bandEnd) : bandEnd);
    };
    std::size_t wanted = 0;
    int y = bodyTop - geometry.scrollY;
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        if (i == foot)
            y = footY;
        const int h = geometry.heightFor(tracks[i].track->id);
        if (inSight(i, y, h))
            ++wanted;
        y += geometry.rowHeight(*tracks[i].track);
    }
    const auto addStrip = [&] {
        auto strip = std::make_unique<MixerStrip>(*this);
        addChildComponent(*strip);
        strips_.push_back(std::move(strip));
    };
    while (strips_.size() < wanted)
        addStrip();
    const auto isDragging = [](const auto &strip) { return strip->dragging(); };
    const bool anyDragging = std::ranges::any_of(strips_, isDragging);
    y = bodyTop - geometry.scrollY;
    std::size_t used = 0;
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        if (i == foot)
            y = footY;
        const auto id = tracks[i].track->id;
        const int h = geometry.heightFor(id);
        if (inSight(i, y, h) && used < wanted) {
            // A resize can move a pinned Return to an earlier pool slot. Keep the component
            // receiving the pointer with its track, even when different rows come into view.
            if (anyDragging) {
                const auto first = std::next(strips_.begin(), static_cast<std::ptrdiff_t>(used));
                const auto active = std::find_if(first, strips_.end(), [id](const auto &strip) {
                    return strip->dragging() && strip->track() == id;
                });
                if (active != strips_.end()) {
                    std::iter_swap(first, active);
                } else if ((*first)->dragging()) {
                    const auto available = std::find_if_not(first, strips_.end(), isDragging);
                    if (available == strips_.end()) {
                        addStrip();
                        std::swap(strips_[used], strips_.back());
                    } else {
                        std::iter_swap(first, available);
                    }
                }
            }
            auto &s = *strips_[used++];
            if (s.track() != id && !s.dragging())
                s.bind(id);
            s.setBounds(0, y, getWidth(), h);
            s.setVisible(true);
            // The foot's strips stand in front of a track's partly scrolled under them.
            if (i >= foot)
                s.toFront(false);
        }
        y += geometry.rowHeight(*tracks[i].track);
    }
    for (std::size_t i = used; i < strips_.size(); ++i)
        if (!strips_[i]->dragging())
            strips_[i]->setVisible(false);
}
void MixerPanel::resetPeakLevels() {
    peakLevels.clear();
    for (auto &strip : strips_) {
        strip->peakHold.held = 0;
        strip->peakHold.repaint();
    }
}
void MixerPanel::setProcessingTime(const engine::TrackProcessingBlock *reading) {
    if (!reading) {
        if (!impactByTrack_.empty()) {
            impactByTrack_.clear();
            lastFrames_ = lastBlock_ = 0;
            repaint();
        }
        return;
    }
    if (!reading->frames || reading->block == lastBlock_)
        return;
    // Count all callbacks between repaints. A new graph starts its own totals.
    const bool reset = !lastBlock_ || reading->totalFrames <= lastFrames_ ||
                       reading->block < lastBlock_ || reading->tracks.size() != impactByTrack_.size();
    if (reset)
        impactByTrack_.clear();
    const auto frames = reset ? reading->frames : reading->totalFrames - lastFrames_;
    double sum = 0;
    for (const auto &track : reading->tracks) {
        auto &impact = impactByTrack_[track.track];
        const auto ns = reset || track.totalNanoseconds < impact.total ? track.nanoseconds
                                                                      : track.totalNanoseconds - impact.total;
        const auto fraction = static_cast<double>(ns) * reading->sampleRate / (1.e9 * static_cast<double>(frames));
        impact.average = reset ? fraction : impact.average + .2 * (fraction - impact.average);
        impact.total = track.totalNanoseconds;
        sum += impact.average;
    }
    lastBlock_ = reading->block;
    lastFrames_ = reading->totalFrames;
    // Manual 18.9 gives relative impact. Use six equal shares of the Set's measured work.
    for (const auto &track : reading->tracks) {
        auto &impact = impactByTrack_[track.track];
        impact.lit = sum > 0 ? static_cast<int>(std::round(6. * impact.average / sum)) : 0;
    }
    for (const auto &strip : strips_)
        if (strip->isVisible())
            strip->repaint(0, strip->getHeight() - MixerStrip::kImpactHeight, strip->getWidth(), MixerStrip::kImpactHeight);
}

void MixerPanel::frame(bool changed, MixerPeakFrame *peaks) noexcept {
    if (changed) {
        // A deleted track's Peak Level goes with it, so an id used again starts at -Inf.
        for (auto at = peakLevels.begin(); at != peakLevels.end();)
            at = root.reader().findTrack(at->first) != nullptr ? std::next(at) : peakLevels.erase(at);
        // Cancel any active drag whose track or rack chain was deleted before recycling strips.
        for (auto &s : strips_)
            if (s->dragging() && root.reader().findTrack(s->track()) == nullptr)
                s->cancelDrags(true);
        for (auto &c : chains_) {
            if (!c->dragging())
                continue;
            const auto *owner = root.reader().findTrack(c->track_);
            if (!owner || std::none_of(owner->rackChains.begin(), owner->rackChains.end(),
                                       [id = c->chain()](const auto &node) { return node.id == id; }))
                c->cancelDrags(true);
        }
        place();
    }
    for (auto &s : strips_)
        if (s->isVisible())
            s->frame(changed, peaks);
    for (auto &s : chains_)
        if (s->isVisible()) s->frame(peaks);
}
void MixerPanel::paint(juce::Graphics &g) {
    if (vertical_) {
        // Live's mixer: grey right of the last strip.
        g.fillAll(look::panel);
        return;
    }
    // Live's arrangement frame above the rows; the columns' grey under the last track.
    g.fillAll(look::band);
    const int top = root.arrangement.topHeight();
    const auto &geometry = root.arrangement.geometry;
    // Under the last track down to the foot, or to the bottom without one.
    const int footY = top + geometry.footTop(root.reader());
    int bottom = top - geometry.scrollY + geometry.tracksHeight(root.reader());
    bottom = std::clamp(bottom, top, std::min(footY, getHeight()));
    g.setColour(look::panel);
    g.fillRect(0, bottom, getWidth(), std::max(0, getHeight() - bottom - ArrangementView::kTimeRulerHeight));
    g.setColour(look::separator);
    g.fillRect(0, bottom, 2, getHeight() - bottom);
    // Beside each track's "+ Insert Take Lane" button in the names' column, its key (the take lanes
    // sheet, ADR-0247 d1).
    {
        const auto rows = geometry.rows(root.reader());
        const auto foot = geometry.footStart(rows);
        const auto band = rowsBand();
        juce::Graphics::ScopedSaveState keep(g);
        g.reduceClipRegion(0, band.getStart(), getWidth(), std::max(0, std::min(footY, band.getEnd()) - band.getStart()));
        g.setColour(look::textDim);
        g.setFont(look::font(look::fontSmall));
        int y = top - geometry.scrollY;
        for (std::size_t i = 0; i < foot; ++i) {
            const auto &track = *rows[i].track;
            y += geometry.rowHeight(track);
            if (geometry.heightFor(track.id) > 0 && geometry.hasTakeLaneFooter(track))
                g.drawText(TrackHeaderList::kInsertTakeLaneKey, 8, y - ArrangementGeometry::takeLaneFooterHeight,
                           std::max(0, getWidth() - 12), ArrangementGeometry::takeLaneFooterHeight,
                           juce::Justification::centredLeft, true);
        }
    }
    paintTop(g);
}
void MixerPanel::paintTop(juce::Graphics &g) const {
    g.setColour(look::band);
    g.fillRect(0, 0, getWidth(), rowsBand().getStart());
}
juce::Range<int> MixerPanel::rowsBand() const noexcept {
    if (vertical_)
        return {0, getHeight()};
    const int top = root.arrangement.topHeight();
    const int lanes = root.arrangement.geometry.lanesHeight;
    return {top, lanes > 0 ? std::min(getHeight(), top + lanes) : getHeight()};
}
void MixerPanel::paintOverChildren(juce::Graphics &g) {
    // The rows scroll with the lanes; above and below them, Live's frame stays in front: a row
    // scrolled partly above the lanes shows no more than the lanes do (UI-ARCHITECTURE §4).
    if (vertical_) {
        if (trackDrop_) {
            g.setColour(look::accent);
            if (trackDrop_->intoGroup)
                g.drawRect(trackDrop_->x, 0, kStripWidth, MixerStrip::kTitleHeight, 2);
            else {
                const int x = std::clamp(trackDrop_->x - 1, 0, std::max(0, getWidth() - 2));
                g.fillRect(x, 0, 2, getHeight());
            }
        }
        return;
    }
    const int bottom = rowsBand().getEnd();
    paintTop(g);
    // Below the lanes, as paint() leaves it: the columns' grey, the frame's band at the foot.
    const int ruler = getHeight() - ArrangementView::kTimeRulerHeight;
    g.setColour(look::panel);
    g.fillRect(0, bottom, getWidth(), std::max(0, ruler - bottom));
    g.setColour(look::band);
    g.fillRect(0, std::max(bottom, ruler), getWidth(), getHeight() - std::max(bottom, ruler));
    g.setColour(look::separator);
    g.fillRect(0, bottom, 2, getHeight() - bottom);
}
void MixerPanel::mouseDown(const juce::MouseEvent &e) {
    if (e.mods.isPopupMenu())
        contextMenu(e.getScreenPosition());
}
void MixerPanel::contextMenu(juce::Point<int> where) {
    juce::PopupMenu m;
    // ADI's addition, shown where a mix is made (ADR-0203 d2, ADR-0195 d4).
    m.addItem("Auto Gain Stage: gated RMS, -18 dBFS",
              [safe = SafePointer<MixerPanel>(this)] {
                  if (safe && safe->autoGain)
                      safe->autoGain(false);
              });
    m.addItem("Auto Gain Stage: integrated loudness, -18 LUFS",
              [safe = SafePointer<MixerPanel>(this)] {
                  if (safe && safe->autoGain)
                      safe->autoGain(true);
              });
    showContextMenu(std::move(m), where);
}
void MixerPanel::showContextMenu(juce::PopupMenu menu, juce::Point<int> where) {
    showContextMenu(std::move(menu), juce::PopupMenu::Options{}.withTargetScreenArea({where.x, where.y, 1, 1}));
}
void MixerPanel::showContextMenu(juce::PopupMenu menu, const juce::PopupMenu::Options &options) {
    if (menu.getNumItems() == 0)
        return;
    if (contextMenuPresenter) {
        contextMenuPresenter(std::move(menu));
        return;
    }
    menu.showMenuAsync(options);
}
void MixerPanel::scrollSendsBy(int rows, std::size_t shown) {
    const auto first = firstSend(shown);
    const auto last = sendReturns_.size() - shown;
    if (rows < 0)
        sendOffset_ = first - std::min(first, static_cast<std::size_t>(-rows));
    else
        sendOffset_ = first + std::min(last - first, static_cast<std::size_t>(rows));
    if (sendOffset_ == first)
        return;
    for (auto &strip : strips_)
        if (strip->isVisible()) {
            strip->layoutSends();
            strip->repaint();
        }
}
bool MixerPanel::scrollSends(const juce::MouseEvent &e, const juce::MouseWheelDetails &w) {
    const auto sections = columnSections(getHeight());
    if (sections.sends == 0 || sections.sends == sendReturns_.size() || w.deltaY == 0.f ||
        std::abs(w.deltaX) > std::abs(w.deltaY) || e.mods.isShiftDown())
        return false;
    const auto at = e.getEventRelativeTo(this).getPosition();
    const int top = MixerStrip::kMixerTop + sections.inOut;
    if (at.y < top || at.y >= top + MixerStrip::sendsHeight(sections.sends) || !getLocalBounds().contains(at) ||
        std::none_of(strips_.begin(), strips_.end(), [&](const auto &strip) {
            return strip->isVisible() && strip->getBounds().contains(at);
        }))
        return false;

    int rows = w.deltaY < 0.f ? 1 : -1;
    if (w.isSmooth) {
        // A trackpad sends fractions of a wheel tick. Accumulate travel until a slot has passed.
        sendWheelFraction_ -= w.deltaY * (300.f / MixerStrip::kSendPitch);
        rows = static_cast<int>(sendWheelFraction_);
        sendWheelFraction_ -= static_cast<float>(rows);
    } else
        sendWheelFraction_ = 0.f;
    if (rows != 0)
        scrollSendsBy(rows, sections.sends);
    const auto first = firstSend(sections.sends);
    if ((w.deltaY > 0.f && first == 0) || (w.deltaY < 0.f && first + sections.sends == sendReturns_.size()))
        sendWheelFraction_ = 0.f;
    return true;
}
void MixerPanel::mouseWheelMove(const juce::MouseEvent &e, const juce::MouseWheelDetails &w) {
    if (vertical_) {
        if (scrollSends(e, w))
            return;
        sendWheelFraction_ = 0.f;
        // Elsewhere the Mixer View scrolls sideways, whichever way the wheel turns.
        const float delta = std::abs(w.deltaX) > std::abs(w.deltaY) ? w.deltaX : w.deltaY;
        scrollX_ -= static_cast<int>(delta * 300);
        previewTrackDrop(std::nullopt);
        placeColumns();
        return;
    }
    // The rows belong to the arrangement's lanes: the wheel scrolls both.
    root.arrangement.mouseWheelMove(e, w);
}
MixerViewResizer::MixerViewResizer(AdiRootComponent &r) : root(r) {
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    setTitle("Mixer View height");
}
void MixerViewResizer::mouseDown(const juce::MouseEvent &) {
    start = root.state().mixerViewHeight;
    lastDelta = 0;
}
void MixerViewResizer::mouseDrag(const juce::MouseEvent &e) {
    constexpr int step = 18;
    lastDelta = e.getDistanceFromDragStartY();
    root.resizeMixerView(start - juce::roundToInt(static_cast<double>(lastDelta) / step) * step);
}
void MixerViewResizer::mouseUp(const juce::MouseEvent &e) {
    if (e.getDistanceFromDragStartY() != lastDelta && (e.mouseWasDraggedSinceMouseDown() || movedPastSlop(e)))
        mouseDrag(e);
    root.persist();
}
} // namespace adi::ui
