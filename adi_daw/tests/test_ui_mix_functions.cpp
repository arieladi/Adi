// SPDX-License-Identifier: AGPL-3.0-or-later
// Retained function controls and prepared drag targets, with a software peer only.
// No native host, OS window, desktop input, capture or audio device is involved.
#include "../src/juce/ui_shell.hpp"
#include "ui_escape_drag.hpp"
#include "../src/juce/ui_look.hpp"
#include "../src/juce/ui_stack_picker.hpp"
#include "adi/ui/project_document.hpp"
#include "adi/ui/progress_labels.hpp"
#include "temp_directory.hpp"
#include "juce/builtin_host.hpp"
#include "juce/mix_function_host.hpp"
#include "juce/device_bridge.hpp"
#include "adi/gesture_presentation.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include "ui_fake_peer.hpp"
#include "ui_test_hygiene.hpp"
#include "ui_picture_compare.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iostream>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace adi;
using namespace adi::ui;
namespace adi::ui {
struct MixFocusTestAccess {
    static const auto &match(const MixFocus &focus) { return focus.match_; }
    static auto matchCaption(const MixFocus &focus) { return focus.matchCaption_; }
    static bool hasMatchPath(const MixFocus &focus) { return !focus.matchPath_.isEmpty(); }
    static bool aligned(const MixFocus &focus) { return focus.scopeRange_ && focus.sum_; }
    static bool waitingForAlignment(const MixFocus &focus) { return focus.alignment_ != MixFocus::Alignment::Ready; }
    static bool independent(const MixFocus &focus) {
        return !focus.scopeRange_ && !focus.sum_ && focus.scopeHasTrace_ &&
               std::all_of(focus.scopeSumPaths_.begin(), focus.scopeSumPaths_.end(),
                           [](const auto &path) { return path.isEmpty(); }) &&
               std::all_of(focus.members_.begin(), focus.members_.end(),
                           [](const auto &member) { return !member.scopePaths[0].isEmpty(); });
    }
    static bool spectraWithoutMask(const MixFocus &focus) {
        return focus.masked_.empty() && !focus.sum_ &&
               std::all_of(focus.members_.begin(), focus.members_.end(),
                           [](const auto &member) { return !member.path.isEmpty(); });
    }
    static bool scopeInterval(const MixFocus &focus, std::int64_t first, std::size_t frames, double rate) {
        return focus.scopeRange_ && focus.scopeRange_->first == first && focus.scopeRange_->frames == frames &&
               focus.scopeRange_->sampleRate == rate && focus.sum_;
    }
    static bool sumPulseAt(const MixFocus &focus, float position, float value) {
        return scopePulseAt(focus.plot_, focus.scopeSumPaths_[0], position, value);
    }
    static bool differencePulseAt(const MixFocus &focus, float position, float value) {
        return scopePulseAt(focus.plot_, focus.scopeDifferencePaths_[0], position, value);
    }
    static bool hasDifference(const MixFocus &focus) { return focus.differenceRenderedRevision_.has_value(); }
    static bool scopePulseAt(juce::Rectangle<float> plot, const juce::Path &path, float position, float value) {
        if (plot.isEmpty()) return false;
        juce::Path::Iterator vertices(path);
        while (vertices.next()) {
            if (vertices.elementType != juce::Path::Iterator::lineTo) continue;
            const auto relative = (vertices.x1 - plot.getX()) / plot.getWidth();
            const auto amplitude = 2.f * (plot.getCentreY() - vertices.y1) / plot.getHeight();
            if (std::abs(relative - position) <= .013f && std::abs(amplitude - value) <= .015f) return true;
        }
        return false;
    }
    static bool flatScopePaths(const MixFocus &focus) {
        const auto oneSegment = [](const juce::Path &path) {
            juce::Path::Iterator vertices(path);
            return vertices.next() && vertices.elementType == juce::Path::Iterator::startNewSubPath &&
                   vertices.next() && vertices.elementType == juce::Path::Iterator::lineTo && !vertices.next();
        };
        return std::ranges::all_of(focus.scopeSumPaths_, oneSegment) &&
               std::ranges::all_of(focus.members_, [&](const auto &member) {
                   return std::ranges::all_of(member.scopePaths, oneSegment);
               });
    }
    static adi::uitest::ComparisonPicture scopePicture(MixFocus &focus) {
        const auto plot = focus.plot_.toNearestInt();
        return adi::uitest::pictureForComparison(juce::Image::RGB, plot.getWidth(), plot.getHeight(),
                                                [&focus, plot](juce::Graphics &g) {
                                                    g.setOrigin(-plot.getX(), -plot.getY());
                                                    focus.paint(g);
                                                });
    }
    static bool sumStrokeAt(MixFocus &focus, float value) {
        const auto plot = focus.plot_;
        if (plot.isEmpty()) return false;
        juce::Image image(juce::Image::RGB, focus.getWidth(), focus.getHeight(), true, juce::SoftwareImageType{});
        {
            juce::Graphics g(image);
            focus.paint(g);
        }
        const auto y = juce::roundToInt(plot.getCentreY() - value * plot.getHeight() * .5f);
        const juce::Colour stroke = look::text;
        const auto matches = [stroke](juce::Colour pixel) {
            return std::abs(pixel.getRed() - stroke.getRed()) <= 12 &&
                   std::abs(pixel.getGreen() - stroke.getGreen()) <= 12 &&
                   std::abs(pixel.getBlue() - stroke.getBlue()) <= 12;
        };
        for (const float position : {.2f, .4f, .6f, .8f}) {
            const auto x = juce::roundToInt(plot.getX() + plot.getWidth() * position);
            if (!matches(image.getPixelAt(x, y - 1)) && !matches(image.getPixelAt(x, y)) &&
                !matches(image.getPixelAt(x, y + 1))) return false;
        }
        return true;
    }
    static bool compactScope(const MixFocus &focus) { return focus.sumLabel_.isEmpty(); }
    static bool sumOverRangeInk(MixFocus &focus) {
        const auto plot = focus.plot_.toNearestInt();
        const auto left = plot.getX(), top = focus.scroll_.getBottom();
        const auto right = focus.sumLabel_.isEmpty() ? plot.getRight() : focus.sumLabel_.getX();
        juce::Image image(juce::Image::RGB, focus.getWidth(), focus.getHeight(), true, juce::SoftwareImageType{});
        {
            juce::Graphics g(image);
            focus.paint(g);
        }
        const juce::Colour indicator = look::record;
        for (auto y = top; y < plot.getY(); ++y)
            for (auto x = left; x < right; ++x) {
                const auto pixel = image.getPixelAt(x, y);
                if (std::abs(pixel.getRed() - indicator.getRed()) <= 16 &&
                    std::abs(pixel.getGreen() - indicator.getGreen()) <= 16 &&
                    std::abs(pixel.getBlue() - indicator.getBlue()) <= 16) return true;
            }
        return false;
    }
};
} // namespace adi::ui
namespace {
int checks = 0, failures = 0;
void check(bool value, const char *what) {
    ++checks;
    if (!value) { ++failures; std::printf("FAIL %s\n", what); }
}
struct MenuItem {
    juce::String name;
    bool enabled = false, ticked = false;
    std::function<void()> action;
};
std::vector<MenuItem> menuItems(const juce::PopupMenu &menu) {
    std::vector<MenuItem> items;
    for (juce::PopupMenu::MenuItemIterator it(menu); it.next();) {
        const auto &item = it.getItem();
        items.push_back({item.text, item.isEnabled, item.isTicked, item.action});
    }
    return items;
}
DevicePanelData makePanel(std::int64_t id, bool plugin, const char *name) {
    DevicePanelData data;
    data.id = id; data.track = 2; data.chain = 22; data.instance = 71;
    data.available = true; data.name = name; data.uid = "org.adidaw.mix.limiter";
    data.plugin = plugin; data.latency = 476;
    data.declared.push_back({"gain", "Gain", true});
    data.resolved.entries.push_back({"gain", false});
    data.resolved.modifiableCount = 1;
    panel::Record record;
    record.id = "gain"; record.name = "Gain"; record.stored = record.playing = .25;
    record.text = "6.0 dB";
    data.records.push_back(record); data.defaults["gain"] = .25;
    return data;
}
struct Event {
    std::int64_t device;
    engine::ParamEventKind kind;
    std::uint64_t instance;
    double value;
    std::string parameter{};
};
// Exercises the actual GUI callback/coordinator seam without opening hardware.
struct SimulatedDevice final : juce::AudioIODevice {
    explicit SimulatedDevice(const juce::String &name = "Owned callback fixture") : AudioIODevice(name, "test") {}
    double rate = 48000.;
    int frames = 256;
    juce::StringArray getOutputChannelNames() override { return {"L", "R"}; }
    juce::StringArray getInputChannelNames() override { return {}; }
    juce::Array<double> getAvailableSampleRates() override { return {44100., 48000.}; }
    juce::Array<int> getAvailableBufferSizes() override { return {256, 512}; }
    int getDefaultBufferSize() override { return 256; }
    juce::String open(const juce::BigInteger &, const juce::BigInteger &, double, int) override { return {}; }
    void close() override {}
    bool isOpen() override { return true; }
    void start(juce::AudioIODeviceCallback *) override {}
    void stop() override {}
    bool isPlaying() override { return true; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return frames; }
    double getCurrentSampleRate() override { return rate; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { return juce::BigInteger(3); }
    juce::BigInteger getActiveInputChannels() const override { return {}; }
    int getOutputLatencyInSamples() override { return 0; }
    int getInputLatencyInSamples() override { return 0; }
};
void audioDeviceStatus(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto doc = ProjectDocument::open(directory / "device-notice.adi", true, {}, error);
    check(bool(doc), "SC-28: an open project for device status");
    if (!doc)
        return;
    AdiRootComponent root(doc->view(), doc->ops(), doc->mailbox(), commands, doc->views(), doc->sessionState(),
                          "device-status");
    int settingsOpened = 0;
    root.openAudioSettings = [&] { ++settingsOpened; };
    root.setSize(1440, 900);
    SimulatedDevice primary("Primary interface"), alternate("Alternate interface");
    device::DeviceBridge bridge(*doc);
    const auto publish = [&] {
        if (auto message = bridge.takeDeviceProblem(); message.isNotEmpty())
            root.status.setAudioDeviceProblem(std::move(message));
    };

    bridge.audioDeviceAboutToStart(&primary);
    bridge.audioDeviceStopped();
    primary.frames = 512;
    bridge.audioDeviceAboutToStart(&primary);
    publish();
    check(bridge.core().isOpen() && !root.status.audioSettings.isVisible(),
          "SC-28: an in-place restart does not warn");

    bridge.audioDeviceStopped();
    bridge.audioDeviceAboutToStart(&alternate);
    bridge.acknowledgeDeviceSetup();
    publish();
    check(!root.status.audioSettings.isVisible(), "SC-28: changing devices in Settings does not warn");

    bridge.audioDeviceStopped();
    bridge.audioDeviceAboutToStart(&primary);
    publish();
    check(root.status.audioDeviceProblem().contains("Alternate interface") && root.status.audioSettings.isVisible(),
          "SC-28: an unexpected stop is reported even when a different interface opens immediately");
    root.status.audioSettings.onClick();
    check(settingsOpened == 1, "SC-28: the Status Bar can open Audio Settings");

    std::thread driver([&] { bridge.audioDeviceError("Driver lost its connection"); });
    driver.join();
    publish();
    root.say("Kept the audio recorded before the interruption.");
    check(root.status.audioDeviceProblem().contains("Driver lost its connection") &&
              root.error() == "Kept the audio recorded before the interruption.",
          "SC-28: driver details and the take's outcome are both available in the Status Bar");
    check(bridge.takeDeviceProblem().isEmpty(), "SC-28: each driver fault is consumed once");

    root.status.setAudioDeviceProblem({});
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", 4}, {"armed", true}};
    const bool recording = doc->ops().submit(arm).ok && doc->synchronise() && doc->startRecording(0, 1, false);
    check(recording, "SC-28: a take is recording when its device stops");
    constexpr int frames = 512;
    std::array<float, frames> input{}, left{}, right{};
    input.fill(0.25f);
    const float *inputs[]{input.data()};
    float *outputs[]{left.data(), right.data()};
    if (recording)
        bridge.audioDeviceIOCallbackWithContext(inputs, 1, outputs, 2, frames, {});
    bridge.audioDeviceError("Stream ended");
    bridge.audioDeviceStopped();
    publish();
    check(!bridge.core().isOpen() && root.status.audioDeviceProblem().contains("Primary interface") &&
              root.status.audioDeviceProblem().contains("Stream ended"),
          "SC-28: a stopped driver releases the document and reports the stop and the error");
    const bool settled = doc->settleRecording();
    const auto landed = doc->takeLanded();
    check(settled && landed && landed->ok && landed->clips.size() == 1,
          "SC-28: the stopped driver still leaves its captured audio to land");
}
struct KeyProbe final : device::DeviceInstance {
    device::DeviceIdentity identity_;
    double keyPeak = 0, choice = 0;
    device::ParamDescriptor descriptor;
    explicit KeyProbe(const char *uid = "owned.key", const char *parameter = "choice") {
        identity_.format = "internal";
        identity_.uid = uid;
        descriptor.id = parameter;
        descriptor.name = "Choice";
        descriptor.shape = device::ParamShape::Menu;
        descriptor.stepCount = 13;
        for (int i = 0; i < 13; ++i)
            descriptor.choiceLabels.push_back(std::to_string(i));
    }
    std::int32_t paramCount() const noexcept override { return 1; }
    const device::ParamDescriptor *paramAt(std::int32_t i) const noexcept override {
        return i == 0 ? &descriptor : nullptr;
    }
    device::ParamValue getParam(const std::string &) const noexcept override {
        return device::ParamValue::fromNormalized(choice);
    }
    bool setParam(const std::string &, const device::ParamValue &v) override {
        choice = v.normalized;
        return true;
    }
    const device::DeviceIdentity &identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    std::int32_t sidechainInputChannels() const noexcept override { return 2; }
    void process(const engine::NodeIo &io) noexcept override {
        for (int c = 0; c < io.channels; ++c)
            for (int i = io.blockOffset; i < io.blockOffset + io.frames; ++i) {
                const auto key = io.sidechain && io.sidechain[c] ? io.sidechain[c][i] : 0.f;
                keyPeak = std::max(keyPeak, std::abs(double(key)));
                if (io.out && io.out[c])
                    io.out[c][i] = key;
            }
    }
};
struct CallbackTone final : engine::Node {
    std::array<float, 2> channels{.25f, .25f};
    void process(const engine::NodeIo &io) noexcept override {
        if (!io.out) return;
        for (int c = 0; c < std::min(io.channels, 2); ++c)
            if (io.out[c])
                std::fill_n(io.out[c] + io.blockOffset, io.frames, channels[static_cast<std::size_t>(c)]);
    }
};
void callbackKeys(AppCommands &commands, const std::filesystem::path &directory) {
    StoreError status{};
    const auto path = directory / "callback-keys.adi";
    auto store = Store::create(path, status);
    store->db().exec("INSERT INTO tracks(id,kind,name) "
                     "VALUES(1,'master','Main'),(2,'audio','Key'),(3,'audio','Programme');"
                     "INSERT INTO device_chains(id,track_id,name) VALUES(3,3,'Devices');"
                     "INSERT INTO plugin_refs(id,format,uid,name) "
                     "VALUES(77,'internal','owned.key','Owned key');"
                     "INSERT INTO devices(id,chain_id,ord,name,plugin_ref_id) "
                     "VALUES(30,3,0,'Target',77);");
    store.reset();
    std::string error;
    auto doc = ProjectDocument::open(
        path, false,
        [](const engine::DeviceRequest &, std::string &) { return std::make_unique<KeyProbe>(); }, error);
    check(bool(doc), "callback key document opens");
    if (!doc)
        return;
    CallbackTone tone;
    doc->session().setSourcesFor([&](std::int64_t track) {
        return track == 2 ? std::vector<engine::Node *>{&tone} : std::vector<engine::Node *>{};
    });
    SimulatedDevice hardware;
    device::DeviceBridge bridge(*doc);
    bridge.setRequestedBlockSize(256);
    bridge.audioDeviceAboutToStart(&hardware);
    doc->session().graph().setFadeFrames(0);
    doc->session().transport().play();
    gesture::EnginePresentation presentation(doc->view(), doc->session());
    auto adopt = [&] {
        auto source = appliedSource(doc->store());
        return presentation.adoptCommitted(
            doc->store(), {source, History(doc->store()).head(), source.sequence()}, nullptr);
    };
    check(adopt().state != gesture::PresentationState::Refused,
          "GUI coordinator adopts initial callback graph");
    std::array<float, 256> l{}, r{};
    std::array<float *, 2> out{l.data(), r.data()};
    auto render = [&] {
        auto *probe = static_cast<KeyProbe *>(doc->session().instanceFor(30));
        probe->keyPeak = 0;
        for (int b = 0; b < 8; ++b)
            bridge.audioDeviceIOCallbackWithContext(nullptr, 0, out.data(), 2, 256, {});
        return probe->keyPeak;
    };
    check(render() == 0, "unrouted callback key is silent");
    for (const auto *tap : {"pre_fx", "post_fx", "post_mixer"}) {
        doc->tick(10);
        const auto data = doc->parameterFeed().current()->front();
        check(doc->setDeviceKey(data, 2, tap), "callback route commits through document");
        check(adopt().state != gesture::PresentationState::Refused, "GUI coordinator adopts routed graph");
        check(render() == .25, "DeviceBridge callback retains key after "
                               "coordinator graph publication");
        check(doc->deviceAction("track.rename", {{"id", 2}, {"name", std::string("Key ") + tap}}),
              "non-topology edit commits");
        check(adopt().state != gesture::PresentationState::Refused && render() == .25,
              "scalar coordinator generation retains auxiliary samples");
    }
    // Every asynchronous choice must survive a stale frame before delivery,
    // and use the same real document/Undo authority as the retained surfaces.
    doc->setParameterDemand(doc.get(), {30});
    doc->tick(100);
    auto shown = doc->parameterFeed().current()->front();
    AdiRootComponent root(doc->view(), doc->ops(), doc->mailbox(), commands, doc->views(),
                          doc->sessionState(), "menu");
    auto record = shown.parameters().front();
    ParameterControl control(root.devices, 30, record, 0);
    control.parameterGesture = [&](const std::string &id, engine::ParamEventKind kind, double value) {
        return doc->parameterGestureExpected(30, id, kind, value, shown.runtime, shown.instance);
    };
    auto *probe = static_cast<KeyProbe *>(doc->session().instanceFor(30));
    std::int64_t menuClock = 100;
    const auto pump = [&] {
        doc->tick(menuClock += 20);
        render();
        doc->tick(menuClock += 20);
    };
    for (int i = 1; i <= 13; ++i) {
        const auto before = probe->choice;
        const auto head = History(doc->store()).head();
        const double next = double(i % 13) / 12.;
        control.menu.setSelectedId(1 + i % 13, juce::dontSendNotification);
        control.present(record,
                        0);      // an intervening paint still has the previous value
        control.menu.onChange(); // deliver JUCE's deferred callback
                                 // deterministically, with no OS message loop
        pump();
        check(probe->choice == next, "every asynchronous Menu choice applies despite stale presentation");
        const bool undone = doc->ops().undo().ok;
        const bool synchronized = doc->synchronise();
        pump();
        const auto undoHead = History(doc->store()).head();
        const bool undoOkay = undone && synchronized && undoHead == head && probe->choice == before;
        if (!undoOkay)
            std::printf("MENU undo %d ok=%d sync=%d head=%lld/%lld value=%.17g/%.17g "
                        "error=%s\n",
                        i, undone, synchronized, static_cast<long long>(undoHead.value_or(-1)),
                        static_cast<long long>(head.value_or(-1)), probe->choice, before,
                        doc->error().c_str());
        check(undoOkay, "one Undo reverses exactly one Menu choice");
        const bool redone = doc->ops().redo().ok && doc->synchronise();
        pump();
        check(redone && probe->choice == next, "one Redo restores Menu choice");
        shown = doc->parameterFeed().current()->front();
        record = shown.parameters().front();
        control.present(record, 0);
    }
    bridge.audioDeviceStopped();
}
void callbackAnalyzerRateChange(const std::filesystem::path &directory) {
    constexpr std::int64_t mainTrack = 1;
    constexpr std::int64_t programmeTrack = 2;
    constexpr int fftSize = 1024;
    StoreError status{};
    const auto path = directory / "analyzer-rate.adi";
    auto store = Store::create(path, status);
    check(bool(store), "sample rate fixture creates a project");
    if (!store) return;
    store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'master','Main'),(2,'audio','Programme');"
                     "INSERT INTO mixer_strip(track_id,volume_db) VALUES(1,0),(2,0);");
    store.reset();

    CallbackTone tone;
    tone.channels = {.375f, .125f};
    std::string error;
    auto doc = ProjectDocument::open(path, false, {}, error);
    check(bool(doc), "sample rate fixture opens through ProjectDocument");
    if (!doc) return;
    doc->session().setSourcesFor([&](std::int64_t track) {
        return track == programmeTrack ? std::vector<engine::Node *>{&tone} : std::vector<engine::Node *>{};
    });
    SimulatedDevice hardware;
    device::DeviceBridge bridge(*doc);
    doc->session().graph().setFadeFrames(0);
    bridge.setRequestedBlockSize(hardware.frames);
    bridge.audioDeviceAboutToStart(&hardware);
    // A newly opened device has no configured outputs until the app reads the Channel
    // Configuration (SC-624). Main plays on its pair only once that pair is configured.
    bridge.setTrackStereoPairs(1u);
    doc->session().transport().play();

    const auto broker = doc->analysis();
    SharedAnalysis::Request request{mainTrack, engine::ScopePoint::PostFader, fftSize};
    request.outputs = SharedAnalysis::Scope;
    auto scope = broker->acquire(request);
    request.outputs = SharedAnalysis::Spectrogram;
    auto spectrogram = broker->acquire(request);
    auto meter = broker->acquireStereoMeter(mainTrack, {});
    const auto leasesSurvive = [&] {
        const auto stats = broker->stats();
        return doc->analysis() == broker && scope.available() && spectrogram.available() && meter.available() &&
               stats.consumers == 3 && stats.domains == 2 && stats.taps == 1;
    };
    check(bridge.lastOpen().opened && leasesSurvive(), "one project Main tap feeds both windows and the stereo meter");

    std::array<std::array<float, 256>, 2> pcm{};
    std::array<float *, 2> out{pcm[0].data(), pcm[1].data()};
    const auto render = [&](int callbacks) {
        for (int i = 0; i < callbacks; ++i)
            bridge.audioDeviceIOCallbackWithContext(nullptr, 0, out.data(), 2, hardware.frames, {});
        broker->pump(); // Direct bounded pass; no requestFrame or view refresh rebinds the tap.
    };
    const auto freshAnalysis = [&] {
        const auto frame = scope.read();
        const auto reading = meter.readStereoMeter();
        if (!frame || frame != spectrogram.read() || !reading ||
            frame->scopeLeft.size() != fftSize || frame->scopeRight.size() != fftSize ||
            frame->columns.empty() || !frame->columns.back().binsDbfs) return false;
        const auto allValue = [](const auto &samples, float value) {
            return std::all_of(samples.begin(), samples.end(), [value](float sample) { return sample == value; });
        };
        return bridge.core().oversizeRefusals() == 0 &&
               frame->request.track == mainTrack && frame->advancing &&
               frame->sampleRate == hardware.rate && reading->sampleRate == hardware.rate &&
               frame->generation == reading->generation &&
               allValue(frame->scopeLeft, tone.channels[0]) && allValue(frame->scopeRight, tone.channels[1]) &&
               allValue(std::span(pcm[0]).first(static_cast<std::size_t>(hardware.frames)), tone.channels[0]) &&
               allValue(std::span(pcm[1]).first(static_cast<std::size_t>(hardware.frames)), tone.channels[1]) &&
               reading->reading.maximumPeak == std::array<double, 2>{std::abs(tone.channels[0]), std::abs(tone.channels[1])};
    };
    render(4);
    check(freshAnalysis(), "48 kHz/256 device audio drives Main scope, history and peak publication");
    // Retain the snapshots a frozen reader would own throughout both changes.
    const auto frozen = scope.read();
    const auto frozenMeter = meter.readStereoMeter();
    if (!frozen || !frozenMeter || frozen->columns.empty() || !frozen->columns.front().binsDbfs) {
        bridge.audioDeviceStopped();
        return;
    }
    const auto frozenLeft = frozen->scopeLeft;
    const auto frozenRight = frozen->scopeRight;
    const auto frozenColumnCount = frozen->columns.size();
    const auto frozenBins = frozen->columns.front().binsDbfs;
    const auto frozenBinsData = *frozenBins;
    const auto frozenPeaks = frozenMeter->reading.maximumPeak;

    const auto verifyReplacement = [&](const auto &previous, const auto &previousMeter) {
        const auto position = scope.sourcePosition();
        check(bridge.lastOpen().opened && leasesSurvive() && previous &&
                  position.generation > previous->generation && position.written == 0 &&
                  spectrogram.sourcePosition().generation == position.generation &&
                  meter.sourcePosition().generation == position.generation &&
                  !scope.read() && !spectrogram.read() && !meter.readStereoMeter(),
              "device prepare invalidates old results and preserves the same three leases before any analyser frame");
        render(1);
        check(!scope.read() && !spectrogram.read(),
              "a partial new window cannot resurrect samples or history from the former tap");
        render(3);
        check(freshAnalysis(), "current-rate PCM and metering reach the retained Main leases without reopening the project");
        const auto next = scope.read();
        const auto nextMeter = meter.readStereoMeter();
        check(previous && previousMeter && next && nextMeter && next->generation > previous->generation &&
                  next->sourceEpoch > previous->sourceEpoch && nextMeter->epoch > previousMeter->epoch &&
                  next->generation == position.generation && !next->columns.empty() &&
                  std::all_of(next->columns.begin(), next->columns.end(), [&](const auto &column) {
                      return column.binsDbfs && std::none_of(previous->columns.begin(), previous->columns.end(),
                          [&](const auto &old) { return old.binsDbfs == column.binsDbfs; });
                  }),
              "new source epochs publish only spectrogram columns acquired from the replacement tap");
    };
    const auto streamTime = bridge.core().streamTime();
    hardware.rate = 44100.;
    tone.channels = {-.25f, .0625f};
    bridge.audioDeviceAboutToStart(&hardware);
    bridge.setTrackStereoPairs(1u);
    check(bridge.core().reconfigurations() == 1 && bridge.core().streamTime() == streamTime,
          "the open device changes only its sample rate, preserving block size and stream clock");
    verifyReplacement(frozen, frozenMeter);

    const auto beforeStop = scope.read();
    const auto meterBeforeStop = meter.readStereoMeter();
    bridge.audioDeviceStopped();
    tone.channels = {.03125f, -.125f};
    bridge.audioDeviceAboutToStart(&hardware);
    bridge.setTrackStereoPairs(1u);
    check(bridge.core().reconfigurations() == 0 && bridge.core().streamTime() == 0,
          "stopping and reopening at the same format exercises the DeviceBridge open path");
    verifyReplacement(beforeStop, meterBeforeStop);
    check(frozen->sampleRate == 48000. && frozen->scopeLeft == frozenLeft && frozen->scopeRight == frozenRight &&
              frozen->columns.size() == frozenColumnCount && frozen->columns.front().binsDbfs == frozenBins &&
              *frozenBins == frozenBinsData &&
              frozenMeter->sampleRate == 48000. && frozenMeter->reading.maximumPeak == frozenPeaks,
          "a retained frozen scope, spectrogram and meter snapshot stays immutable across both replacements");
    bridge.audioDeviceStopped();
}
void functions(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto document = ProjectDocument::open(directory / "function-tabs.adi", true, {}, error);
    check(document != nullptr, "component project opens without a native host");
    if (!document) return;
    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands,
                          document->views(), document->sessionState(), "function-tabs");
    root.setSize(1200, 800);
    UiPeerRoot peer;
    peer.setSize(1200, 800); peer.setVisible(true); peer.addToDesktop(0);
    check(dynamic_cast<UiFakePeer *>(peer.getPeer()), "test input uses UiFakePeer");
    peer.addAndMakeVisible(root);
    auto publication = std::make_shared<ParameterPublication>();
    publication->push_back(makePanel(21, true, "External limiter"));
    publication->push_back(makePanel(20, false, "Limiter"));
    auto &strip = root.devices;
    strip.setVisible(true);
    strip.publication = [&] { return publication; };
    strip.targetCurrent = [&](std::int64_t device, const engine::DeviceRuntimeToken &, std::uint64_t stamp) {
        return std::any_of(publication->begin(), publication->end(), [&](const auto &data) {
            return data.id == device && data.instance == stamp && data.available;
        });
    };
    std::vector<Event> events;
    bool rejectValue = false;
    strip.guardedGesture = [&](std::int64_t device, const std::string &, engine::ParamEventKind kind,
                                double value, const engine::DeviceRuntimeToken &, std::uint64_t stamp) {
        events.push_back({device, kind, stamp, value});
        return kind != engine::ParamEventKind::Value || !rejectValue;
    };
    std::string op;
    Payload payload;
    strip.submit = [&](const std::string &name, Payload data) { op = name; payload = std::move(data); return true; };
    int additions = 0;
    mix::Function added = mix::Function::Eq;
    strip.functionAvailability = [](mix::Function kind) {
        return kind == mix::Function::Limiter || kind == mix::Function::Compressor
            ? mix::Availability{true, {}} : mix::Availability{false, "Core pending"};
    };
    strip.addFunction = [&](mix::Function kind, std::int64_t track) {
        ++additions; added = kind; return track == 2;
    };
    int moves = 0;
    DevicePanelData moved;
    std::optional<std::int64_t> movedBefore;
    strip.moveFunction = [&](const DevicePanelData &expected, std::int64_t track, std::optional<std::int64_t> before) {
        ++moves; moved = expected; movedBefore = before; return track == 2;
    };
    strip.frame(2);
    check(strip.addTab.isVisible() && strip.panels.size() == 2, "chain-end add tab appears beside actual authored devices");
    if (strip.panels.size() != 2) return;
    auto *ordinary = strip.panels[0].get();
    auto *native = strip.panels[1].get();
    check(!ordinary->nativeFunction() && native->nativeFunction() &&
              native->nativeFunction()->kind == mix::Function::Limiter,
          "external UID coincidence remains an ordinary plug-in; native identity is explicit");
    check(native->parameterPages.empty(), "a plain Limiter without group descriptors invents no Clip page");
    {
        DevicePanelView card(strip, publication->back(), true);
        card.setSize((look::workspaceSegmentWidth * 3), look::mixStackRow);
        card.present(publication->back());
        const auto *gain = card.controls.empty() ? nullptr : card.controls.front().get();
        check(gain && gain->isVisible() && gain->getBottom() <= card.getHeight() &&
                  !card.configureButton.isVisible(), "the compact Limiter retains its actual Gain control");
        card.setSize((look::workspaceSegmentWidth * 3) * 2, look::mixStackFocusedRow);
        check(gain && card.controls.front().get() == gain && gain->isVisible(),
              "the expanded card uses the same owned control as the compact card");
    }
    check(!ordinary->beginFunctionDrag(), "ordinary plug-ins cannot enter the native function drag path");
    {
        constexpr auto oldRefusal = "Earlier device action was refused.";
        constexpr auto newRefusal = "Fixture device cannot be loaded.";
        constexpr auto uid = "fixture.builtin";
        bool allow = false;
        root.loadBuiltin = [&](const std::string &device, DeviceLoadTarget to) {
            if (device != uid || to.track != 2 || to.before != ordinary->id || to.newInstrumentTrack) return false;
            if (!allow) root.say(newRefusal);
            return allow;
        };
        root.say(oldRefusal);
        check(!root.insertDevice(uid, 2, ordinary->id) && root.error() == newRefusal,
              "a refused built-in insertion retains its own status");
        allow = true;
        check(root.insertDevice(uid, 2, ordinary->id) && root.error().empty(),
              "a successful built-in insertion clears the earlier device status");
        // A load that succeeds with a word of its own (a plug-in that did not load stays in the chain,
        // bypassed, and the Status Bar says why) keeps that word; only an older one is cleared.
        constexpr auto placeholder = "Fixture did not load; it stays in the chain, bypassed. Undo removes it.";
        root.loadBuiltin = [&](const std::string &device, DeviceLoadTarget to) {
            if (device != uid || to.track != 2 || to.before != ordinary->id || to.newInstrumentTrack) return false;
            root.say(placeholder);
            return true;
        };
        root.say(oldRefusal);
        check(root.insertDevice(uid, 2, ordinary->id) && root.error() == placeholder,
              "a load that stays as a placeholder keeps its own reason in the Status Bar");
        root.loadBuiltin = {};

        strip.holdsCopy = [] { return true; };
        strip.paste = [&](std::int64_t track, std::optional<std::int64_t> before) {
            return track == 2 && before == ordinary->id;
        };
        root.say(oldRefusal);
        check(strip.clipboard(DeviceChainStrip::Clip::Paste, ordinary->id) && root.error().empty(),
              "a successful device paste clears the earlier status on the real chain-strip path");
        strip.holdsCopy = {};
        strip.paste = {};
    }
    int duplicates = 0;
    strip.duplicate = [&](std::int64_t, std::int64_t, std::optional<std::int64_t>) { ++duplicates; return true; };
    const auto commandItems = menuItems(native->commands());
    const auto duplicate = std::find_if(commandItems.begin(), commandItems.end(), [](const auto &item) { return item.name == "Duplicate"; });
    check(duplicate != commandItems.end() && !duplicate->enabled &&
              !strip.clipboard(DeviceChainStrip::Clip::Duplicate, native->id) && duplicates == 0,
          "native function duplication cannot evade the one-function-per-channel rule");
    check(native->title.getTooltip().contains("476 samples") && native->title.getTooltip().contains("Native Mix View"),
          "native panel says its real latency and movable function scope");
    auto items = menuItems(strip.functionMenu());
    check(items.size() == 5, "add menu has exactly the five director-confirmed functions");
    if (items.size() != 5) return;
    check(!items[0].enabled && items[0].name.contains("Core pending") && items[1].enabled && !items[1].ticked &&
              items[4].ticked && !items[4].enabled,
          "menu distinguishes absent unavailable cores, addable core and already-present native function");
    constexpr auto existingNotice = "Previous status";
    constexpr auto staleNotice = "This Add menu is out of date. Reopen it and try again.";
    auto staleAction = items[1].action;
    root.say(existingNotice);
    strip.cancelFunctionInteractions();
    check(root.error() == existingNotice, "cancelling the Device View add menu alone leaves the Status Bar alone");
    const auto cancelHead = History(document->store()).head();
    staleAction();
    check(additions == 0 && root.error() == staleNotice && History(document->store()).head() == cancelHead,
          "attempting the cancelled Device View choice explains the refusal with no insertion or undo step");
    items = menuItems(strip.functionMenu()); items[1].action();
    check(additions == 1 && added == mix::Function::Compressor, "current enabled menu action calls shared insertion once");
    staleAction = menuItems(strip.functionMenu())[1].action;
    strip.frame(3); strip.frame(2);
    root.say(existingNotice);
    staleAction();
    check(additions == 1 && root.error() == staleNotice && History(document->store()).head() == cancelHead,
          "changing channels refuses the old Device View choice and says to reopen the menu");
    {
        root.chooseMixViewTab(static_cast<int>(MixViewPanel::Tab::Stack));
        root.setMixView(true, false);
        root.frame();
        auto &stack = root.mixViewPanel.stack;
        root.arrangement.geometry.selection.track = 2;
        root.publishSelection();
        stack.frame(root.reader());
        const auto toolbar = menuItems(stack.functionMenu());
        check(toolbar.size() > 1 && toolbar[1].enabled && toolbar[1].action,
              "the toolbar Add menu offers its current channel's Compressor");
        const auto beforeCommit = root.current();
        check(document->deviceAction("track.rename", {{"id", 2}, {"name", "Renamed while Add was open"}}) &&
                  root.current() != beforeCommit,
              "a real authored track commit invalidates the open toolbar menu");
        const auto toolbarHead = History(document->store()).head();
        root.say(existingNotice);
        if (toolbar.size() > 1 && toolbar[1].action) toolbar[1].action();
        check(additions == 1 && root.error() == staleNotice && History(document->store()).head() == toolbarHead,
              "a stale toolbar choice only reports the refusal and leaves the latest commit and Undo intact");
        stack.frame(root.reader());
        PluginEntry reference;
        reference.format = "vst3";
        reference.uid = "fixture.vendor.unique";
        reference.name = "Fixture VST";
        reference.kind = PluginEntry::Kind::MidiEffect;
        PluginScan scan;
        scan.phase = PluginScan::Phase::Done;
        scan.listed = 1;
        scan.listing.plugins = {reference, reference};
        root.browser.setPluginScan(scan);
        int plugIns = 0;
        root.loadPlugin = [&](const auto& picked, DeviceLoadTarget to, bool guessed) {
            if (picked.uid == reference.uid && picked.subtype == "midi_effect" &&
                to.track == 2 && !to.before && !to.newInstrumentTrack && !guessed)
                ++plugIns;
            return true;
        };
        auto menu = stack.rowAddMenu(stack.model().rowRef(2));
        const auto result = menuItems(menu);
        const auto named = [&](const auto& label) {
            return std::find_if(result.begin(), result.end(), [&](const auto &item) { return item.name == label; });
        };
        const auto plugin = named("Fixture VST (VST3)");
        const auto limiter = named("Limiter");
        check(!result.empty() && result.front().name == "Mix View tools" && named("Devices") < named("Plug-ins") &&
              named("Plug-ins") < plugin && plugin != result.end() &&
              limiter != result.end() && limiter->ticked && !limiter->enabled &&
              std::count_if(result.begin(), result.end(), [&](const auto& item) { return item.name == plugin->name; }) == 1,
              "the picker orders devices after tools, deduplicates plug-ins and ticks the existing function");
        StackAddPicker picker(menu);
        auto* search = dynamic_cast<juce::TextEditor*>(picker.getChildComponent(0));
        auto* list = dynamic_cast<juce::ListBox*>(picker.getChildComponent(1));
        check(search && list, "the picker exposes a search field and a named menu");
        if (search && list) {
            search->setText("fixture vst", false);
            search->onTextChange();
            check(list->getListBoxModel()->getNumRows() == 2 && list->getSelectedRow() == 1 &&
                      list->getListBoxModel()->getNameForRow(1) == "Fixture VST (VST3)",
                  "case-insensitive search focuses the matching device and exposes its accessible name");
            search->onReturnKey();
        }
        check(plugIns == 1, "Enter loads the matching plug-in with its catalogue kind on the captured row");
        root.say(existingNotice);
        if (search) search->onEscapeKey();
        stack.cancelInteractions();
        check(root.error() == existingNotice, "dismissing the row picker alone does not report a refusal");
        if (search) search->onReturnKey();
        check(plugIns == 1 && root.error() == staleNotice && History(document->store()).head() == toolbarHead,
              "attempting a stale filtered row choice says to reopen and creates no edit or Undo step");
        root.browser.setPluginScan({});
        root.loadPlugin = {};
        root.setMixView(false, false);
        strip.frame(2);
    }
    ordinary = strip.panels[0].get(); native = strip.panels[1].get();
    native->enabled.onClick();
    check(op == "device.remove" && payload.at("id").get<std::int64_t>() == 20,
          "native function deactivation removes it through the shared undoable device op");
    auto submit = strip.submit;
    strip.submit = [](const std::string &, Payload) { return false; };
    native->enabled.setToggleState(false, juce::dontSendNotification);
    native->enabled.onClick();
    check(native->enabled.getToggleState(), "refused native removal restores its authored active state");
    strip.submit = submit;
    check(strip.setEnabledExpected(publication->back(), false) && op == "device.remove",
          "shared compact/native activation authority removes instead of bypassing");
    publication = std::make_shared<ParameterPublication>(*publication);
    publication->back().enabled = false;
    strip.frame(2); native = strip.panels[1].get(); ordinary = strip.panels[0].get();
    native->enabled.onClick();
    check(op == "device.setEnabled" && payload.at("enabled").get<bool>() &&
              payload.at("id").get<std::int64_t>() == 20,
          "expanded activation recovers an already-disabled native function");
    publication = std::make_shared<ParameterPublication>(*publication);
    publication->back().enabled = true;
    publication->back().playingEnabled = false;
    strip.frame(2); native = strip.panels[1].get(); ordinary = strip.panels[0].get();
    native->enabled.onClick();
    check(op == "device.setEnabled" && payload.at("enabled").get<bool>() &&
              payload.at("id").get<std::int64_t>() == 20,
          "clicking an automated-off native function activates and overrides instead of removing it");
    publication = std::make_shared<ParameterPublication>(*publication);
    publication->back().playingEnabled = true;
    strip.frame(2); native = strip.panels[1].get();
    native->enabled.onClick();
    check(op == "device.setEnabled" && !payload.at("enabled").get<bool>() &&
              payload.at("id").get<std::int64_t>() == 20,
          "clicking an automated-on native function overrides it off instead of removing it");
    publication = std::make_shared<ParameterPublication>(*publication);
    publication->back().playingEnabled.reset();
    strip.frame(2); native = strip.panels[1].get(); ordinary = strip.panels[0].get();
    ordinary->enabled.onClick();
    check(op == "device.setEnabled" && payload.at("id").get<std::int64_t>() == 21,
          "ordinary plug-in activator keeps ordinary bypass semantics");
    {
        const auto targetCurrent = strip.targetCurrent;
        const auto reenter = [&](DevicePanelData expected, bool validate, const char *command, const char *label) {
            const bool authored = expected.enabled;
            const bool requested = !authored;
            Payload arguments{{"id", expected.id}};
            if (std::string_view(command) == "device.setEnabled") arguments["enabled"] = requested;
            int validations = 0, submissions = 0;
            bool sameTarget = false, sameEdit = false;
            strip.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &, std::uint64_t stamp) {
                ++validations;
                sameTarget = id == expected.id && stamp == expected.instance;
                // Model a reentrant refresh while the borrowed record stays alive.
                expected.enabled = requested;
                return validate && sameTarget;
            };
            strip.submit = [&](const std::string &name, Payload p) {
                ++submissions;
                sameEdit = name == command && p == arguments;
                return true;
            };
            const bool result = strip.setEnabledExpected(expected, requested);
            strip.targetCurrent = targetCurrent;
            strip.submit = submit;
            check(validations == 1 && sameTarget && result == validate &&
                      (validate ? submissions == 1 && sameEdit : submissions == 0),
                  label);
        };
        reenter(publication->back(), true, "device.remove", "active native click retains removal through revalidation");
        auto bypassed = publication->back();
        bypassed.enabled = false;
        reenter(bypassed, true, "device.setEnabled", "bypassed native click retains recovery through revalidation");
        reenter(publication->front(), true, "device.setEnabled", "ordinary revalidated click keeps bypass semantics");
        reenter(publication->back(), false, "device.remove", "refused revalidation submits no activation edit");
    }
    check(native->beginFunctionDrag() && native->functionDragTarget() &&
              native->functionDragTarget()->id == 20 && native->functionDragTarget()->instance == 71,
          "a function drag retains its authored identity and current instance");
    check(strip.dropFunction(*native, 21) && moves == 1 && moved.id == 20 && moved.instance == 71 && movedBefore == 21 &&
              !native->functionDragTarget(),
          "drop forwards one captured move and clears its drag owner before the callback");
    {
        const auto currentTarget = strip.targetCurrent;
        const auto submitMove = strip.moveFunction;
        // The destination can replace its panels during validation. Keep the drag source alive independently.
        DevicePanelView dragSource(strip, publication->back(), true);
        check(dragSource.beginFunctionDrag(), "independent source starts a native drag on the displayed track");
        bool changedDestination = false;
        std::optional<std::int64_t> submittedTrack;
        strip.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &runtime, std::uint64_t stamp) {
            const bool valid = currentTarget(id, runtime, stamp);
            strip.frame(3);
            changedDestination = strip.panels.empty();
            return valid;
        };
        strip.moveFunction = [&](const DevicePanelData &, std::int64_t track, std::optional<std::int64_t>) {
            submittedTrack = track;
            return true;
        };
        const bool accepted = strip.dropFunction(dragSource, 21);
        strip.targetCurrent = currentTarget;
        strip.moveFunction = submitMove;
        check(changedDestination, "validating the drop updates the destination to another track");
        check(!accepted && !submittedTrack, "destination track change refuses the drop without submitting a move");
        strip.frame(2);
        if (strip.panels.size() != 2) { check(false, "original track restores its device panels"); return; }
        native = strip.panels[1].get();
    }
    check(native->beginFunctionDrag(), "a second drag captures the displayed instance");
    publication = std::make_shared<ParameterPublication>(*publication);
    publication->back().instance = 72;
    check(!strip.dropFunction(*native, 21) && moves == 1, "publication replacement rejects an old drag before mutation");
    strip.frame(2);
    native = strip.panels[1].get();
    check(native->presentedInstance() == 72 && !native->functionDragTarget(), "new runtime rebuilds the retained function panel");
    if (native->controls.size() != 1) { check(false, "native descriptor makes its real parameter control"); return; }
    auto *control = native->controls.front().get();
    events.clear();
    control->slider.onDragStart(); control->slider.setValue(.4, juce::sendNotificationSync); control->slider.onDragEnd();
    check(events.size() == 3 && events[0].kind == engine::ParamEventKind::Begin &&
              events[1].kind == engine::ParamEventKind::Value && events[2].kind == engine::ParamEventKind::End &&
              events[0].instance == 72 && events[2].value == .4,
          "one native drag uses the common exact-instance begin/value/end route");
    events.clear();
    control->slider.onDragStart(); control->slider.setValue(.5, juce::sendNotificationSync);
    strip.cancelFunctionInteractions(); control->slider.onDragEnd();
    check(events.size() == 3 && events.back().kind == engine::ParamEventKind::Cancel && events.back().value == .5,
          "owner cancellation closes its gesture once; a late release cannot close another owner");
    events.clear();
    control->slider.onDragStart(); rejectValue = true;
    control->slider.setValue(.6, juce::sendNotificationSync); control->slider.onDragEnd();
    check(events.size() == 3 && events.back().kind == engine::ParamEventKind::Cancel && events.back().value == .5,
          "rejected parameter move cancels the last accepted preview");
    rejectValue = false;
    events.clear();
    control->slider.onDragStart();
    publication = std::make_shared<ParameterPublication>(*publication); publication->back().instance = 73;
    strip.cancelFunctionInteractions(); control->slider.onDragEnd();
    check(events.size() == 2 && events.back().kind == engine::ParamEventKind::Cancel && events.back().instance == 72,
          "stale cancellation reaches the retained old owner rather than the replacement runtime");
    strip.frame(2); native = strip.panels[1].get(); control = native->controls.front().get();
    events.clear();
    control->slider.onDragStart(); peer.setVisible(false);
    check(events.size() == 2 && events.back().kind == engine::ParamEventKind::Cancel,
          "ancestor hiding ends a native gesture without a frame or native input");
    bool foreignLive = true;
    const auto beforeForeign = additions;
    strip.setVisible(false);
    auto foreign = menuItems(strip.functionMenuFor(3, [&] { return foreignLive; }));
    foreign[1].action();
    check(additions == beforeForeign + 1 && menuItems(strip.functionMenu())[4].ticked,
          "explicit-target add menu works for another visible owner without retargeting the hidden strip");
    foreignLive = false; foreign[1].action();
    check(additions == beforeForeign + 1, "expired foreign add-menu owner cannot add later");
    peer.removeChildComponent(&root); peer.removeFromDesktop();
}
void processingIssuePresentation(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto document = ProjectDocument::open(directory / "processing-issue.adi", true, {}, error);
    check(document != nullptr, "processing issue component project opens without a native host");
    if (!document) return;
    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands,
                          document->views(), document->sessionState(), "processing-issue");
    root.setSize(1200, 800);
    UiPeerRoot peer;
    peer.setSize(1200, 800); peer.setVisible(true); peer.addToDesktop(0);
    peer.addAndMakeVisible(root);
    auto publication = std::make_shared<ParameterPublication>();
    publication->push_back(makePanel(20, false, "A long authored device name retained through configuration failure"));
    auto &strip = root.devices;
    strip.setVisible(true);
    strip.publication = [&] { return publication; };
    strip.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &, std::uint64_t stamp) {
        return publication->front().id == id && publication->front().instance == stamp &&
               publication->front().available;
    };
    std::vector<engine::ParamEventKind> events;
    strip.guardedGesture = [&](std::int64_t, const std::string &, engine::ParamEventKind kind,
                                double, const engine::DeviceRuntimeToken &, std::uint64_t) {
        events.push_back(kind);
        return true;
    };
    strip.frame(2);
    check(strip.panels.size() == 1 && strip.panels.front()->controls.size() == 1,
          "processing issue fixture has one real editable control");
    if (strip.panels.size() != 1 || strip.panels.front()->controls.size() != 1) return;
    auto *panel = strip.panels.front().get();
    auto *control = panel->controls.front().get();
    const auto titleBounds = panel->title.getBounds();
    const auto panelWidth = panel->widthFor(160);
    const auto ordinaryTooltip = panel->title.getTooltip();
    check(panel->title.getButtonText() == juce::String(publication->front().name) &&
              !ordinaryTooltip.contains("Configuration failed"),
          "ordinary processing has no failure warning");
    control->slider.onDragStart();
    publication = std::make_shared<ParameterPublication>(*publication);
    publication->front().processingIssue = "The configuration worker could not start.";
    strip.frame(2);
    check(strip.panels.front().get() == panel && panel->controls.front().get() == control &&
              panel->presentedInstance() == 71 && control->isEnabled() && panel->enabled.isEnabled(),
          "nonfatal processing issue retains the exact panel, runtime, control and activator");
    check(panel->title.getButtonText().startsWith("Configuration failed") &&
              panel->title.getButtonText().contains(juce::String(publication->front().name)) &&
              panel->title.getTooltip().contains("The configuration worker could not start.") &&
              panel->title.getTooltip().contains("To retry, reopen this project using File > Open Project.") &&
              panel->title.getTooltip().contains("476 samples"),
          "header puts configuration failure first and retains the device name and detailed latency tooltip");
    check(panel->title.getBounds() == titleBounds && panel->widthFor(160) == panelWidth &&
              events == std::vector<engine::ParamEventKind>{engine::ParamEventKind::Begin},
          "status publication neither expands layout nor ends an active gesture");
    strip.frame(2);
    control->slider.setValue(.4, juce::sendNotificationSync); control->slider.onDragEnd();
    check(events == std::vector<engine::ParamEventKind>{engine::ParamEventKind::Begin,
                  engine::ParamEventKind::Value, engine::ParamEventKind::End},
          "repeated failed-status presentation still permits the ordinary exact-owner edit");
    publication = std::make_shared<ParameterPublication>(*publication);
    publication->front().processingIssue.clear();
    strip.frame(2);
    check(strip.panels.front().get() == panel && panel->controls.front().get() == control &&
              panel->title.getButtonText() == juce::String(publication->front().name) &&
              panel->title.getTooltip() == ordinaryTooltip && panel->widthFor(160) == panelWidth &&
              control->isEnabled() && events.size() == 3,
          "recovery removes status text without rebuilding controls or emitting another edit");
    peer.removeChildComponent(&root); peer.removeFromDesktop();
}
DevicePanelData makePagedPanel() {
    auto data = makePanel(30, false, "Clip / Limiter");
    data.declared.clear(); data.resolved.entries.clear(); data.records.clear(); data.defaults.clear();
    const auto add = [&](const char *id, const char *name, const char *group, const char *groupName, bool enable, double value) {
        data.declared.push_back({id, name, true}); data.resolved.entries.push_back({id, false});
        panel::Record r; r.id = id; r.name = name; r.playing = r.stored = value;
        if (enable) { r.shape = panel::Shape::Switch; r.stepCount = 2; }
        data.records.push_back(r); data.defaults[id] = value;
        data.parameterGroups[id] = {group, groupName, enable};
    };
    // Existing Limiter ids may come first in the backend; display order still follows audio.
    add("lgain", "Limiter Gain", "limiter", "Limiter", false, .25);
    add("lenable", "Limiter On", "limiter", "Limiter", true, 1.);
    add("cgain", "Clip Gain", "clip", "Clip", false, .25);
    add("cenable", "Clip On", "clip", "Clip", true, 1.);
    add("lexport", "Limiter Export Quality", "limiter", "Limiter", false, 0.);
    data.declared.back().automatable = false;
    data.records.back().shape = panel::Shape::Switch; data.records.back().stepCount = 2;
    add("readonly", "Read-only Status", "limiter", "Limiter", false, .25);
    data.declared.back().modifiable = false; data.declared.back().automatable = false;
    data.resolved.modifiableCount = data.records.size();
    return data;
}
void parameterPages(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto document = ProjectDocument::open(directory / "parameter-pages.adi", true, {}, error);
    check(document != nullptr, "page component project opens headlessly");
    if (!document) return;
    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands,
                          document->views(), document->sessionState(), "parameter-pages");
    root.setSize(1200, 800);
    UiPeerRoot peer;
    peer.setSize(1200, 800); peer.setVisible(true); peer.addToDesktop(0); peer.addAndMakeVisible(root);
    auto publication = std::make_shared<ParameterPublication>(); publication->push_back(makePagedPanel());
    auto &strip = root.devices;
    strip.setVisible(true); strip.publication = [&] { return publication; };
    strip.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &, std::uint64_t instance) {
        return publication->front().id == id && publication->front().instance == instance && publication->front().available;
    };
    std::vector<Event> events;
    bool reject = false;
    strip.guardedGesture = [&](std::int64_t id, const std::string &parameter, engine::ParamEventKind kind,
                                double value, const engine::DeviceRuntimeToken &, std::uint64_t instance) {
        events.push_back({id, kind, instance, value, parameter});
        if (kind == engine::ParamEventKind::Value && reject) return false;
        if (kind == engine::ParamEventKind::Value) {
            publication = std::make_shared<ParameterPublication>(*publication);
            for (auto &r : publication->front().records) if (r.id == parameter) r.stored = r.playing = value;
        }
        return true;
    };
    int actions = 0;
    strip.submit = [&](const std::string &, Payload) { ++actions; return true; };
    strip.frame(2);
    auto *panel = strip.panels.front().get();
    const auto findControl = [&](const std::string &id) -> ParameterControl * {
        const auto at = std::find_if(panel->controls.begin(), panel->controls.end(), [&](const auto &c) { return c->parameter == id; });
        return at == panel->controls.end() ? nullptr : at->get();
    };
    auto *clip = findControl("cgain"), *limiter = findControl("lgain");
    check(panel->parameterPages.size() == 2 && panel->parameterPages[0].id == "clip" &&
              panel->parameterPages[1].id == "limiter" && panel->selectedParameterPage() == "limiter",
          "only provided pages appear in serial Clip then Limiter order, with Limiter selected by default");
    if (!clip || !limiter || panel->parameterPages.size() != 2) return;
    auto *configuration = findControl("lexport"), *readOnly = findControl("readonly");
    check(configuration && configuration->isEnabled() && readOnly && !readOnly->isEnabled() &&
              !publication->front().declared[4].automatable,
          "explicit configuration is editable without automation eligibility, while read-only fields stay disabled");
    events.clear();
    if (configuration) {
        configuration->toggle.setToggleState(true, juce::dontSendNotification);
        configuration->toggle.onClick();
    }
    check(events.size() == 3 && events[1].parameter == "lexport" && events[1].value == 1.,
          "configuration toggle uses the same exact-target Begin Value End callback");
    events.clear();
    if (readOnly) readOnly->slider.onDragStart();
    check(events.empty(), "disabled read-only parameter cannot start a retained edit callback");
    strip.frame(2);
    check(!clip->isVisible() && limiter->isVisible() && !findControl("cenable")->isVisible() &&
              panel->parameterPages[0].enabled->getToggleState() && panel->parameterPages[1].enabled->getToggleState(),
          "selected page filters controls while both real enable parameters remain on");
    events.clear();
    check(panel->chooseParameterPage("clip") && clip->isVisible() && !limiter->isVisible() && events.empty() && actions == 0,
          "page selection changes presentation without processing, parameter writes or device ops");
    panel->chooseParameterPage("limiter");
    check(panel->setParameterPageEnabled("clip", false), "Clip can switch off independently of selected page");
    strip.frame(2);
    check(events.size() == 3 && events[0].parameter == "cenable" && events[1].value == 0 &&
              events[2].kind == engine::ParamEventKind::End && !panel->parameterPages[0].enabled->getToggleState() &&
              panel->parameterPages[1].enabled->getToggleState() && panel->selectedParameterPage() == "limiter" && actions == 0,
          "page enable uses one common begin/value/end gesture and retains the other stage");
    events.clear(); panel->chooseParameterPage("clip");
    check(events.empty() && !panel->parameterPages[0].enabled->getToggleState() &&
              panel->parameterPages[1].enabled->getToggleState(), "selecting inactive Clip never enables it or changes the active Limiter");
    panel->chooseParameterPage("limiter");
    events.clear(); panel->setParameterPageEnabled("limiter", false); strip.frame(2);
    panel->setParameterPageEnabled("clip", true); strip.frame(2);
    check(panel->parameterPages[0].enabled->getToggleState() && !panel->parameterPages[1].enabled->getToggleState() &&
              events.size() == 6 && events[1].parameter == "lenable" && events[4].parameter == "cenable",
          "both stages can be disabled or enabled independently through real parameter ids");
    panel->chooseParameterPage("clip");
    events.clear(); clip->slider.onDragStart(); clip->slider.setValue(.6, juce::sendNotificationSync);
    panel->chooseParameterPage("limiter"); clip->slider.onDragEnd(); clip->slider.setValue(.7, juce::sendNotificationSync);
    check(events.size() == 3 && events.back().kind == engine::ParamEventKind::Cancel && events.back().parameter == "cgain" &&
              events.back().value == .6, "page change cancels the held gesture and hidden callbacks cannot resume it");
    events.clear(); limiter->slider.onDragStart(); panel->chooseParameterPage("clip"); clip->slider.onDragStart();
    limiter->slider.onDragEnd(); clip->slider.setValue(.65, juce::sendNotificationSync); clip->slider.onDragEnd();
    check(events.size() == 5 && events[1].parameter == "lgain" && events[1].kind == engine::ParamEventKind::Cancel &&
              events.back().parameter == "cgain" && events.back().kind == engine::ParamEventKind::End,
          "late release from a hidden page cannot end the new page's gesture");
    events.clear(); reject = true; panel->setParameterPageEnabled("limiter", true); reject = false;
    check(events.size() == 3 && events.back().kind == engine::ParamEventKind::Cancel && events.back().value == 0,
          "rejected page-enable value closes at its last accepted state");
    auto stalePageEnable = panel->parameterPages[0].enabled->onClick;
    publication = std::make_shared<ParameterPublication>(*publication);
    publication->front().parameterGroups["cgain"].groupName = "Clip revised";
    strip.frame(2); events.clear(); stalePageEnable();
    check(events.empty() && panel->parameterPages[0].name == "Clip revised", "superseded page metadata invalidates retained header actions");
    events.clear(); clip->slider.onDragStart(); panel->setVisible(false); clip->slider.onDragEnd();
    check(events.size() == 2 && events.back().kind == engine::ParamEventKind::Cancel,
          "hiding a page panel closes its exact held parameter owner");
    panel->setVisible(true);
    events.clear(); clip->slider.onDragStart(); strip.fold(panel->id); clip->slider.onDragEnd();
    check(events.size() == 2 && events.back().kind == engine::ParamEventKind::Cancel,
          "folding the function closes a held page gesture without waiting for native input");
    strip.fold(panel->id);
    stalePageEnable = panel->parameterPages[0].enabled->onClick;
    publication = std::make_shared<ParameterPublication>(*publication); ++publication->front().instance;
    events.clear(); stalePageEnable();
    check(events.empty(), "page enable rejects a replaced runtime before mutation");
    peer.removeChildComponent(&root); peer.removeFromDesktop();
}
void stackEqSpectrum(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto document = ProjectDocument::open(directory / "stack-eq-spectrum.adi", true, device::withBuiltinDevices(), error);
    check(document && document->addMixFunction(mix::Function::Eq, 2), "Stack spectrum opens a native EQ fixture");
    if (!document) return;
    document->tick(0);
    const auto publication = document->parameterFeed().current();
    const auto eq = std::ranges::find(*publication, "org.adidaw.mix.eq", &DevicePanelData::uid);
    if (eq == publication->end()) return;
    const auto device = eq->id;
    const engine::ScopeSource expected{2, engine::ScopePoint::DeviceOutput, device};
    auto tap = std::make_shared<engine::ScopeTap>(48000, 1.);
    std::vector<engine::ScopeSource> opened, closed;
    auto broker = std::make_shared<SharedAnalysis>(
        [&](engine::ScopeSource source, double) -> std::shared_ptr<const engine::ScopeTap> {
            opened.push_back(source);
            return source == expected ? tap : nullptr;
        }, [&](engine::ScopeSource source) { closed.push_back(source); }, SharedAnalysis::Mode::Manual);
    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands,
                          document->views(), document->sessionState(), "stack-eq-spectrum");
    root.devices.publication = [&] { return document->parameterFeed().current(); };
    root.devices.parameterDemand = [&](const void *owner, const auto &ids) { document->setParameterDemand(owner, ids); };
    root.sharedAnalysis = broker;
    root.state().mixView = true;
    root.state().mixViewTab = static_cast<int>(MixViewPanel::Tab::Stack);
    root.arrangement.geometry.selection.track = 2;
    UiPeerRoot peer;
    peer.setBounds(0, 0, 1200, 720);
    peer.setVisible(true); peer.addToDesktop(0);
    StackTab surface(root);
    surface.setBounds(peer.getLocalBounds()); peer.addAndMakeVisible(surface);
    surface.filterChannels(std::vector<std::int64_t>{2});
    surface.model().setAutoZoom(false, 0);
    surface.frameAt(root.reader(), 500);
    check(opened == std::vector{expected} && broker->stats().consumers == 1,
          "visible EQ graph demands exactly its stable device output");

    const auto findPanel = [&](const auto &walk, juce::Component &parent) -> DevicePanelView * {
        if (auto *item = dynamic_cast<DevicePanelView *>(&parent); item && item->id == device) return item;
        for (auto *child : parent.getChildren())
            if (auto *found = walk(walk, *child)) return found;
        return nullptr;
    };
    const auto paintPanel = [](DevicePanelView &panel) {
        return adi::uitest::pictureForComparison(juce::Image::RGB, panel.getWidth(), panel.getHeight(),
                                                 [&panel](juce::Graphics &g) { panel.paint(g); });
    };
    auto *panel = findPanel(findPanel, surface);
    check(panel != nullptr, "the spectrum uses the existing EQ card");
    if (!panel) return;
    juce::Component::SafePointer<DevicePanelView> card(panel);
    SharedAnalysis::Request request{expected.track, expected.point};
    request.device = expected.device;
    request.channel = SharedAnalysis::Channel::StereoPower;
    auto sibling = broker->acquire(request);
    check(sibling.available() && broker->stats().consumers == 2 && broker->stats().domains == 1 &&
              broker->stats().spectralPlans == 1 && opened.size() == 1,
          "a compatible sibling shares the same tap, FFT plan and worker domain");

    tap->write(static_cast<const float *>(nullptr), nullptr, 1024, 0, false);
    broker->pump(); surface.frameAt(root.reader(), 520);
    const auto silent = paintPanel(*card);
    std::array<float, 1024> left{}, right{};
    for (std::size_t i = 0; i < left.size(); ++i) {
        left[i] = .5f * static_cast<float>(std::sin(2. * std::numbers::pi * 16. * static_cast<double>(i) / static_cast<double>(left.size())));
        right[i] = -left[i];
    }
    tap->write(left.data(), right.data(), static_cast<std::int32_t>(left.size()), 0, false);
    broker->pump(); surface.frameAt(root.reader(), 540);
    const auto audible = paintPanel(*card);
    const auto result = sibling.read();
    int changedPixels = 0;
    const auto graph = card->eqPreviewBounds().toNearestInt();
    const bool withinGraph = adi::uitest::comparePicturePixels(silent, audible, [&](int x, int y) {
        ++changedPixels;
        return graph.contains(x, y);
    });
    if (!result || std::abs(result->binsDbfs[16] + 6.0206f) >= .002f || changedPixels == 0 || !withinGraph)
        std::cout << "Stack spectrum fixture: bin16=" << (result ? result->binsDbfs[16] : -999.f)
                  << ", peak=" << (result ? result->peak[0] : -1.f)
                  << ", changed=" << changedPixels << ", withinGraph=" << withinGraph << '\n';
    check(result && std::abs(result->binsDbfs[16] + 6.0206f) < .002f && changedPixels > 0 && withinGraph,
          "valid antiphase sound after silence changes only pixels clipped to the graph");
    const auto shown = broker->stats();
    const auto width = card->getWidth();
    surface.model().setBaseHeight(122, 550);
    surface.frameAt(root.reader(), 800);
    broker->pump();
    check(card && card->getWidth() != width && broker->stats().transforms == shown.transforms &&
              broker->stats().publications == shown.publications && broker->stats().consumers == shown.consumers,
          "resizing changes graph geometry without requesting a new transform or lease");

    surface.setVisible(false);
    check(broker->stats().consumers == 1 && closed.empty(),
          "hiding the Stack immediately releases its reader while the sibling remains live");
    sibling.reset();
    check(broker->stats().consumers == 0 && closed == std::vector{expected},
          "last hide unbinds the physical EQ tap exactly once");
    surface.setVisible(true);
    surface.frameAt(root.reader(), 850);
    check(broker->stats().consumers == 1, "showing the EQ attaches one new reader");
    surface.filterChannels(std::nullopt);
    surface.setSize(1200, 165);
    surface.frameAt(root.reader(), 900);
    surface.model().scrollTo(surface.model().maxScroll(), 905);
    surface.frameAt(root.reader(), 1200);
    check(broker->stats().consumers == 0 && closed.size() == opened.size(),
          "scrolling all EQ graph pixels outside the viewport unbinds its device tap");
    surface.filterChannels(std::vector<std::int64_t>{2});
    surface.setBounds(peer.getLocalBounds()); surface.frameAt(root.reader(), 1300);
    const auto live = broker->stats();
    surface.suspendParameters(true);
    broker->pump();
    check(live.consumers == 1 && broker->stats().consumers == 0 && broker->stats().workerPasses == live.workerPasses,
          "suspending the window removes its last EQ reader and schedules no idle work");
    peer.removeChildComponent(&surface);
    root.setMixView(false, false);
    root.arrangement.geometry.selection.track = 2;
    root.publishSelection();
    root.setBounds(peer.getLocalBounds());
    peer.addAndMakeVisible(root);
    root.devices.fold(device);
    root.frame();
    const auto undo = document->ops().nextUndo();
    check(root.command(AppCommands::ShowChannelEq), "SC-359: View opens the selected channel's EQ");
    root.frame();
    auto &stackView = root.mixViewPanel.stack;
    check(stackView.model().focus().item.device == device && !root.devices.folded(device) &&
              findPanel(findPanel, stackView) != nullptr,
          "SC-359: the command reveals and focuses the existing EQ even when folded");
    check(undo && document->ops().nextUndo() && undo->txnId == document->ops().nextUndo()->txnId,
          "SC-359: opening the EQ does not edit the song");
    peer.removeChildComponent(&root);
    peer.removeFromDesktop();
}

void stackLimiterReduction(AppCommands &commands, const std::filesystem::path &directory) {
    namespace l = mix::limiter;
    std::string error;
    auto document = ProjectDocument::open(directory / "stack-limiter-reduction.adi", true,
        device::withBuiltinDevices(), error);
    check(document && document->addMixFunction(mix::Function::Limiter, 2),
          "Stack reduction opens a native limiter fixture");
    if (!document) return;
    document->tick(0);
    const auto publication = document->parameterFeed().current();
    const auto row = std::ranges::find(*publication, "org.adidaw.mix.limiter", &DevicePanelData::uid);
    check(row != publication->end(), "fixture exposes the same exact native runtime to the Stack");
    if (row == publication->end()) return;
    const auto runtime = row->runtime;
    const auto device = row->id;
    auto mailbox = std::make_shared<l::ReductionMailbox>();
    mailbox->setPrepared(true);
    int acquisitions = 0;
    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands,
                          document->views(), document->sessionState(), "stack-limiter-reduction");
    root.devices.publication = [&] { return document->parameterFeed().current(); };
    root.devices.parameterDemand = [&](const void *owner, const auto &ids) { document->setParameterDemand(owner, ids); };
    root.state().mixView = true;
    root.state().mixViewTab = static_cast<int>(MixViewPanel::Tab::Stack);
    root.arrangement.geometry.selection.track = 2;
    UiPeerRoot peer;
    peer.setBounds(0, 0, 1200, 720);
    peer.setVisible(true); peer.addToDesktop(0);
    StackTab surface(root);
    surface.setBounds(peer.getLocalBounds()); peer.addAndMakeVisible(surface);
    surface.filterChannels(std::vector<std::int64_t>{2});
    surface.model().setAutoZoom(false, 0);
    surface.model().setBaseHeight(184, 0);
    surface.setLimiterObserver([&](const DevicePanelData &target) {
        if (target.id != device || !target.runtime.sameInstance(runtime)) return l::ReductionMailbox::Lease{};
        ++acquisitions;
        return l::ReductionMailbox::observe(mailbox);
    });
    surface.frameAt(root.reader(), 500);
    check(mailbox->observed() && acquisitions == 1, "expanded visible Limiter card acquires one reading lease");
    const auto locate = [&](const auto &walk, juce::Component &parent) -> DevicePanelView * {
        if (auto *card = dynamic_cast<DevicePanelView *>(&parent); card && card->id == device) return card;
        for (auto *child : parent.getChildren())
            if (auto *found = walk(walk, *child)) return found;
        return nullptr;
    };
    auto *found = locate(locate, surface);
    check(found != nullptr, "the reduction plot lives in the existing Stack device card");
    if (!found) return;
    juce::Component::SafePointer<DevicePanelView> card(found);
    const auto paint = [](DevicePanelView &panel) {
        juce::Image image(juce::Image::RGB, panel.getWidth(), panel.getHeight(), true, juce::SoftwareImageType());
        juce::Graphics g(image);
        panel.paint(g);
        return image;
    };
    const auto rightPeakPixels = [](const juce::Image &image) {
        const auto colour = static_cast<juce::Colour>(look::meterPeak);
        const int x = image.getWidth() - 2 * static_cast<int>(look::gap) - 2;
        int pixels = 0;
        for (int y = DevicePanelView::kTitleHeight; y < image.getHeight(); ++y)
            if (image.getPixelAt(x, y) == colour) ++pixels;
        return pixels;
    };
    const auto empty = paint(*card);
    l::ReductionFrame summary;
    summary.renderBlock = 1;
    summary.observedFrames = 128;
    summary.reduction = {.75f, true};
    mailbox->publishSegment(mailbox->observationEpoch(), summary);
    surface.frameAt(root.reader(), 520);
    const auto peak = paint(*card);
    check(rightPeakPixels(peak) > rightPeakPixels(empty) && acquisitions == 1,
          "the latest measured peak paints a right-hand column without reacquiring the source");
    summary.renderBlock = 2;
    summary.reduction = {};
    mailbox->publishSegment(mailbox->observationEpoch(), summary);
    surface.frameAt(root.reader(), 540);
    const auto missing = paint(*card);
    check(rightPeakPixels(missing) == rightPeakPixels(empty) && mailbox->observed(),
          "an unavailable block paints a genuine gap in place of the latest peak");

    surface.model().setBaseHeight(112, 600);
    surface.frameAt(root.reader(), 950);
    check(!mailbox->observed(), "a compact card releases its reduction lease");
    surface.model().setBaseHeight(184, 980);
    surface.frameAt(root.reader(), 1330);
    check(mailbox->observed() && acquisitions == 2, "re-expansion reacquires an empty observation");
    root.devices.fold(device);
    surface.frameAt(root.reader(), 1360);
    check(!mailbox->observed(), "folded Limiter has no reduction subscription");
    root.devices.fold(device);
    surface.frameAt(root.reader(), 1600);
    check(mailbox->observed() && acquisitions == 3, "unfolding reopens one subscription");
    surface.filterChannels(std::nullopt);
    surface.setSize(1200, 165);
    surface.frameAt(root.reader(), 1640);
    surface.model().scrollTo(surface.model().maxScroll(), 1660);
    surface.frameAt(root.reader(), 2090);
    check(!mailbox->observed(), "a retained Limiter card with its plot fully offscreen releases demand");

    surface.filterChannels(std::vector<std::int64_t>{2});
    surface.setBounds(peer.getLocalBounds());
    surface.frameAt(root.reader(), 2410);
    const auto shown = mailbox->observed();
    auto sibling = l::ReductionMailbox::observe(mailbox);
    surface.setVisible(false);
    check(shown && mailbox->observed(), "hiding a Stack reader preserves a compatible sibling");
    sibling.reset();
    check(!mailbox->observed(), "the last hidden view leaves no producer demand");
    peer.removeChildComponent(&surface); peer.removeFromDesktop();
}

void focusWorkspace(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto doc = ProjectDocument::open(directory / "focus-workspace.adi", true, device::withBuiltinDevices(), error);
    check(doc != nullptr, "Focus opens a project fixture");
    if (!doc) return;

    constexpr std::int64_t first = 71, second = 72, added = 73;
    auto rootOwner = std::make_unique<AdiRootComponent>(doc->view(), doc->ops(), doc->mailbox(), commands,
                                                        doc->views(), doc->sessionState(), "focus-workspace");
    auto &root = *rootOwner;
    root.afterEdit = [&] { doc->synchronise(); };
    bool created = true;
    for (auto id : {first, second, added})
        created = root.submitEdit("track.create", {{"id", id}, {"kind", "audio"},
                                                    {"name", "Focus " + std::to_string(id)}},
                                  "Create Focus track") && created;
    check(created, "Focus fixture creates three authored channels");
    if (!created) return;
    root.arrangement.geometry.selection.track = 2;
    root.publishSelection();

    const auto ownSource = [](engine::ScopeSource source) {
        return source.point == engine::ScopePoint::PostFader &&
               (source.track == first || source.track == second || source.track == added);
    };
    std::vector<std::int64_t> opened, closed;
    auto tap = std::make_shared<engine::ScopeTap>(48000, 1.);
    auto secondTap = std::make_shared<engine::ScopeTap>(48000, 1.);
    auto broker = std::make_shared<SharedAnalysis>(
        [&](engine::ScopeSource source, double) -> std::shared_ptr<const engine::ScopeTap> {
            if (ownSource(source)) opened.push_back(source.track);
            return source.track == second ? secondTap : tap;
        },
        [&](engine::ScopeSource source) { if (ownSource(source)) closed.push_back(source.track); },
        SharedAnalysis::Mode::Manual);
    root.sharedAnalysis = broker;

    UiPeerRoot peer;
    juce::Component docked;
    peer.setSize(1440, 800);
    peer.setVisible(true);
    peer.addToDesktop(0);
    peer.addAndMakeVisible(docked);
    docked.setBounds(peer.getLocalBounds());
    docked.addAndMakeVisible(root);
    root.setBounds(docked.getLocalBounds());
    const auto solo = [&](std::int64_t id) {
        const auto current = root.current();
        const auto *track = current ? current->findTrack(id) : nullptr;
        return track && track->soloed;
    };
    const auto toggleMix = [&] {
        const auto ok = root.command(AppCommands::ToggleMixView);
        root.frame();
        return ok;
    };
    auto &mix = root.mixViewPanel;
    auto &focus = mix.focusPage;
    check(root.submitEdit("track.setSolo", {{"id", first}, {"soloed", true}}, "Solo first") && solo(first) &&
              toggleMix() && mix.tab() == MixViewPanel::Tab::Stack && opened.empty(),
          "one solo opens Stack and attaches no Focus comparison source");
    mix.stack.model().setChannelScope(stack::ChannelScope::WithTools, 0);
    check(toggleMix() && !root.state().mixView, "return to Arrangement before changing the solo group");
    check(root.submitEdit("track.setSolo", {{"id", second}, {"soloed", true}}, "Solo second") && solo(second) &&
              toggleMix() && mix.tab() == MixViewPanel::Tab::Focus && focus.isShowing(),
          "two authored solos open the Focus workspace");

    const auto initial = std::vector{first, second};
    check(focus.channelIds() == initial && focus.mainTrack() == first && opened == initial && closed.empty(),
          "the initial ordered solo membership attaches both post-fader sources once");
    check(mix.channels.focusMemberLabel(first) == "A" && mix.channels.focusMemberLabel(second) == "B" &&
              mix.channels.focusMemberLabel(added).isEmpty(),
          "the browser labels the Focus membership without labelling other channels");
    check(mix.stack.model().shownIndex(first) && mix.stack.model().shownIndex(second) &&
              !mix.stack.model().shownIndex(added),
          "member chains bypass Stack tool scope without adding an unrelated row");

    SharedAnalysis::Request same;
    same.track = first;
    same.channel = SharedAnalysis::Channel::StereoPower;
    auto sibling = broker->acquire(same);
    check(sibling.available() && opened == initial,
          "a compatible comparison consumer shares the existing source");
    check(root.chooseMixViewTab(static_cast<int>(MixViewPanel::Tab::Stack)), "Stack can be chosen explicitly");
    root.frame();
    check(!focus.isShowing() && closed == std::vector{second} && solo(first) && solo(second),
          "leaving Focus releases its comparison leases and keeps all authored solos");
    check(mix.channels.focusMemberLabel(first).isEmpty(), "Stack clears Focus-only badges");
    sibling.reset();
    check(closed == std::vector{second, first},
          "the last compatible reader releases the remaining source");

    check(root.chooseMixViewTab(static_cast<int>(MixViewPanel::Tab::Focus)), "return to the retained Focus group");
    root.frame();
    const auto sourceCloses = closed.size();
    focus.scope.setToggleState(true, juce::dontSendNotification);
    root.frame();
    check(!root.playing() && closed.size() == sourceCloses + 2,
          "stopped Focus Scope releases both member taps while waiting for alignable audio");
    focus.scope.setToggleState(false, juce::dontSendNotification);
    root.frame();

    auto detail = broker->acquire(same);
    auto rawRequest = same;
    rawRequest.outputs = SharedAnalysis::Scope;
    auto waveform = broker->acquire(rawRequest);
    const auto beforeAncestorHide = closed.size();
    docked.setVisible(false);
    check(focus.isVisible() && !focus.isShowing() && closed.size() == beforeAncestorHide + 1 &&
              closed.back() == second && detail.available() && waveform.available(),
          "ancestor hide drops Focus spectrum demand immediately and preserves both sibling readers");
    const auto opensBeforeRestore = opened.size();
    docked.setVisible(true);
    root.frame();
    check(focus.isShowing() && opened.size() == opensBeforeRestore + 1 && opened.back() == second,
          "restoring the parent reattaches only the previously released source");

    engine::Transport driver;
    driver.play(true);
    driver.locate(4096);
    doc->mailbox().publish(driver);
    focus.scope.setToggleState(true, juce::dontSendNotification);
    root.frame();
    std::array<float, 1024> pcm{};
    pcm.fill(.25f);
    tap->write(pcm.data(), pcm.data(), static_cast<std::int32_t>(pcm.size()), 0, true, 1);
    secondTap->write(pcm.data(), pcm.data(), static_cast<std::int32_t>(pcm.size()), 0, true, 1);
    broker->pump();
    root.frame();
    const auto retained = waveform.read();
    check(root.playing() && retained && detail.read() == retained && !retained->scopeLeft.empty() &&
              MixFocusTestAccess::aligned(focus),
          "the detailed analyzer and waveform share a publication and Focus aligns the two live sources");
    check(MixFocusTestAccess::sumStrokeAt(focus, .5f),
          "the Focus Scope visibly overlays the signed sum of two in-phase 0.25 member traces");
    check(MixFocusTestAccess::flatScopePaths(focus),
          "flat Focus member and sum traces contribute just one stroke segment per lane");
    auto floating = std::make_unique<juce::Component>();
    peer.addChildComponent(floating.get());
    floating->setBounds(peer.getLocalBounds());
    const auto beforeReparent = closed.size();
    floating->addChildComponent(&root);
    check(!focus.isShowing() && closed.size() == beforeReparent + 1 && closed.back() == second &&
              waveform.read() == retained && detail.read() == retained,
          "reparenting Focus Scope into a hidden owner drops only its own demand immediately");

    floating->setVisible(true);
    root.frame();
    const auto beforeOwnerClose = closed.size();
    docked.setVisible(false);
    check(focus.isShowing() && closed.size() == beforeOwnerClose,
          "hiding the former docked parent has no effect after reparenting");
    docked.setVisible(true);
    floating.reset();
    check(root.getParentComponent() == nullptr && closed.size() == beforeOwnerClose + 1 &&
              closed.back() == second && waveform.read() == retained && detail.read() == retained,
          "closing a visible hosting component detaches Focus Scope without another frame");

    docked.addAndMakeVisible(root);
    root.frame();
    check(root.submitEdit("transport.setLoop", {{"on", true}, {"start", 0}, {"end", 3840}}, "Loop"),
          "Focus fixture enables the authored Arrangement Loop");
    // Only the second channel observes a repeated heard interval before this frame.
    // The loop does not advance the audio engine's transport control revision.
    pcm.fill(.125f);
    secondTap->write(pcm.data(), pcm.data(), static_cast<std::int32_t>(pcm.size()), 0, true, 1);
    broker->pump();
    root.frame();
    check(MixFocusTestAccess::independent(focus), "loop passes with repeated stamps retain individual traces without a combined sum");
    focus.scope.setToggleState(false, juce::dontSendNotification);
    root.frame();
    broker->pump();
    root.frame();
    check(MixFocusTestAccess::spectraWithoutMask(focus), "Together retains member spectra while withholding a cross-loop mask");
    focus.select(second);
    focus.learnMatch.onClick();
    check(!focus.learnMatch.isEnabled() && !MixFocusTestAccess::match(focus),
          "Match refuses ambiguous loop data even with two selected spectra");
    check(root.submitEdit("transport.setLoop", {{"on", false}, {"start", 0}, {"end", 3840}}, "Loop Off"),
          "Focus fixture disables the authored Arrangement Loop");
    focus.scope.setToggleState(true, juce::dontSendNotification);
    root.frame();
    check(MixFocusTestAccess::waitingForAlignment(focus) && !MixFocusTestAccess::aligned(focus),
          "turning the loop off while playing cannot combine retained loop windows");
    driver.play(false);
    doc->mailbox().publish(driver);
    root.frame();
    driver.play(true);
    doc->mailbox().publish(driver);
    root.frame();
    check(MixFocusTestAccess::waitingForAlignment(focus) && !MixFocusTestAccess::aligned(focus),
          "restarting playback still waits for complete windows beyond the new tap boundaries");
    const auto revision = driver.revision();
    tap->write(pcm.data(), pcm.data(), static_cast<std::int32_t>(pcm.size()), 2048, true, revision);
    secondTap->write(pcm.data(), pcm.data(), static_cast<std::int32_t>(pcm.size()), 2048, true, revision);
    broker->pump();
    root.frame();
    check(MixFocusTestAccess::aligned(focus) && !MixFocusTestAccess::waitingForAlignment(focus),
          "fresh aligned member data restores combined Focus after a stop and start");
    const auto beforeSum = broker->stats();
    tap->write(pcm.data(), pcm.data(), static_cast<std::int32_t>(pcm.size()), 3072, true, revision);
    pcm.fill(-.125f);
    secondTap->write(pcm.data(), pcm.data(), static_cast<std::int32_t>(pcm.size()), 3072, true, revision);
    broker->pump();
    root.frame();
    const auto afterSum = broker->stats();
    check(MixFocusTestAccess::sumStrokeAt(focus, 0.f) && afterSum.taps == beforeSum.taps &&
              afterSum.consumers == beforeSum.consumers,
          "an opposed pair collapses the visible sum to zero immediately without acquiring another analysis reader");
    check(MixFocusTestAccess::flatScopePaths(focus),
          "exact cancellation keeps one centerline segment and does not expand the member paths");
    const auto writeSum = [&](float leftA, float rightA, float leftB, float rightB) {
        std::array<float, 1024> left{}, right{};
        const auto stamp = driver.position();
        const auto frames = static_cast<std::int32_t>(left.size());
        driver.advance(frames);
        doc->mailbox().publish(driver);
        left.fill(leftA); right.fill(rightA);
        tap->write(left.data(), right.data(), frames, stamp, true, driver.revision());
        left.fill(leftB); right.fill(rightB);
        secondTap->write(left.data(), right.data(), frames, stamp, true, driver.revision());
        broker->pump();
        root.frame();
    };
    writeSum(.5f, -.5f, .5f, -.5f);
    check(MixFocusTestAccess::aligned(focus) && !MixFocusTestAccess::sumOverRangeInk(focus),
          "an exact +1 left and -1 right sum leaves the Scope title normal");
    writeSum(.8f, 0.f, .8f, 0.f);
    check(MixFocusTestAccess::aligned(focus) && MixFocusTestAccess::sumOverRangeInk(focus),
          "the Scope title visibly marks an above-unity positive sum on the left channel alone");
    writeSum(0.f, -.8f, 0.f, -.8f);
    check(MixFocusTestAccess::aligned(focus) && MixFocusTestAccess::sumOverRangeInk(focus),
          "the Scope title visibly marks an above-unity negative sum on the right channel alone");
    const auto wideFocus = focus.getBounds();
    focus.setBounds(wideFocus.withWidth(3 * look::mixFocusSourceWidth));
    focus.frame(SnapshotReader(root.current()));
    check(MixFocusTestAccess::compactScope(focus) && MixFocusTestAccess::sumOverRangeInk(focus),
          "the over-range title remains visible at a width without a separate numeric sum readout");
    focus.setBounds(wideFocus);
    writeSum(.8f, -.8f, -.8f, .8f);
    check(MixFocusTestAccess::aligned(focus) && !MixFocusTestAccess::sumOverRangeInk(focus) &&
              broker->stats().consumers == afterSum.consumers && broker->stats().taps == afterSum.taps,
          "the over-range title clears on cancellation without another analysis consumer or tap");

    const auto checkScopeDisplays = [&] {
        juce::ComboBox *layout = nullptr;
        for (auto *child : focus.getChildren()) {
            auto *combo = dynamic_cast<juce::ComboBox *>(child);
            if (combo && combo->getTitle() == "Focus Scope display") layout = combo;
        }
        check(layout && layout->isShowing(), "Focus Scope offers its own display selector");
        if (!layout || !layout->isShowing()) return;
        check(layout->getNumItems() == 5 && layout->getText() == "Overlay" &&
                  layout->getItemText(1) == "Layers" && layout->getItemText(2) == "Stack" &&
                  layout->getItemText(3) == "Sum" && layout->getItemText(4) == "Difference",
              "the scope selector keeps Overlay as the default and offers Layers, Stack, Sum and Difference");
        if (layout->getNumItems() != 5) return;

        writeSum(.25f, .25f, -.125f, -.125f);
        const auto before = broker->stats();
        const auto openedBefore = opened.size(), closedBefore = closed.size();
        const auto overlay = MixFocusTestAccess::scopePicture(focus);
        const auto plotCentre = static_cast<float>(overlay.raster.getHeight()) * .5f;
        const auto sharedRow = [plotCentre](float level) { return plotCentre * (1.f - level); };
        const auto traceAt = [](const juce::Image &image, float row) {
            constexpr std::array positions{.2f, .4f, .6f, .8f};
            const auto y = juce::roundToInt(row);
            return std::ranges::all_of(positions, [&](float position) {
                const auto x = juce::roundToInt(position * static_cast<float>(image.getWidth()));
                return image.getPixelAt(x, y - 1) != look::frame || image.getPixelAt(x, y) != look::frame ||
                       image.getPixelAt(x, y + 1) != look::frame;
            });
        };
        const auto select = [&](int index) {
            layout->setSelectedItemIndex(index, juce::sendNotificationSync);
            return MixFocusTestAccess::scopePicture(focus);
        };
        check(traceAt(overlay.raster, sharedRow(.25f)) && traceAt(overlay.raster, sharedRow(-.125f)) &&
                  traceAt(overlay.raster, sharedRow(.125f)),
              "the original Overlay contains both members and their signed sum");
        const auto layers = select(1);
        check(traceAt(layers.raster, sharedRow(.25f)) && traceAt(layers.raster, sharedRow(-.125f)) &&
                  !traceAt(layers.raster, sharedRow(.125f)),
              "Layers shows both members around one baseline without a sum trace");
        const auto stack = select(2);
        check(traceAt(stack.raster, sharedRow(.25f) * .5f) &&
                  traceAt(stack.raster, plotCentre + sharedRow(-.125f) * .5f) &&
                  !traceAt(stack.raster, sharedRow(.25f)) && !traceAt(stack.raster, sharedRow(-.125f)),
              "Stack moves each member to its own baseline");
        const auto sum = select(3);
        check(traceAt(sum.raster, sharedRow(.125f)) && !traceAt(sum.raster, sharedRow(.25f)) &&
                  !traceAt(sum.raster, sharedRow(-.125f)),
              "Sum displays the signed combination without the member traces");
        const auto restored = select(0);
        check(adi::uitest::samePicturePixels(overlay, restored),
              "returning to Overlay restores the existing plot exactly");
        root.frame();
        const auto after = broker->stats();
        check(after.consumers == before.consumers && after.taps == before.taps &&
                  after.publications == before.publications && after.cursorReads == before.cursorReads &&
                  opened.size() == openedBefore && closed.size() == closedBefore,
              "scope display choices do not acquire, release or reprocess audio sources");
    };
    checkScopeDisplays();
    focus.scope.setToggleState(false, juce::dontSendNotification);
    root.frame();
    const auto checkAlignMeasure = [&] {
        juce::TextButton *measure = nullptr;
        juce::Label *readout = nullptr;
        for (auto *child : focus.getChildren()) {
            if (child->getTitle() == "Measure Focus alignment") measure = dynamic_cast<juce::TextButton *>(child);
            if (child->getTitle() == "Focus alignment preview") readout = dynamic_cast<juce::Label *>(child);
        }
        check(measure && measure->isShowing() && readout, "Together exposes the Focus Align preview");
        if (!measure || !readout) return;
        focus.select(second);
        constexpr int lag = 137;
        std::array<float, 1024> main{}, recipient{};
        const auto sampleAt = [](std::int64_t stamp) {
            auto bits = static_cast<std::uint32_t>(stamp);
            bits = (bits ^ (bits >> 16u)) * 0x7feb352du;
            bits = (bits ^ (bits >> 15u)) * 0x846ca68bu;
            return static_cast<float>((bits ^ (bits >> 16u)) & 0xffffu) / 65536.f - .5f;
        };
        for (int block = 0; block < 6; ++block) {
            const auto stamp = driver.position();
            for (std::size_t i = 0; i < main.size(); ++i) {
                const auto at = stamp + static_cast<std::int64_t>(i);
                main[i] = sampleAt(at);
                recipient[i] = sampleAt(at - lag);
            }
            const auto frames = static_cast<std::int32_t>(main.size());
            driver.advance(frames);
            doc->mailbox().publish(driver);
            tap->write(main.data(), main.data(), frames, stamp, true, driver.revision());
            secondTap->write(recipient.data(), recipient.data(), frames, stamp, true, driver.revision());
            broker->pump();
            root.frame();
        }
        const auto before = broker->stats();
        const auto beforeMeasure = root.current();
        const auto undoBefore = root.undoTitle(false);
        check(measure->isEnabled(), "coincident current audio can Measure without a mailbox Locate");
        measure->onClick();
        check(readout->getText().contains("Measuring"), "preview waits for a worker result");
        broker->pump();
        root.frame();
        check(readout->isShowing() && readout->getText().contains("137 samples") &&
                  readout->getText().contains("2.854 ms") && readout->getText().contains("+1.00"),
              "preview reports the recipient delay and measured candidate correlation");
        const auto measured = broker->stats();
        check(beforeMeasure == root.current() && undoBefore == root.undoTitle(false) &&
                  measured.consumers == before.consumers && measured.taps == before.taps &&
                  measured.transforms == before.transforms,
              "Measure adds no source, FFT, authored timing or undo entry");
        broker->pump();
        root.frame();
        check(broker->stats().workerPasses == measured.workerPasses,
              "holding an Align preview requests no further worker work");
        check(doc->mailbox().post(TransportMailbox::Command::Locate, driver.position()), "queue an Align Locate");
        root.frame();
        check(!readout->isShowing() && !measure->isEnabled(), "a pending same-position Locate clears the preview");
        doc->mailbox().drain(driver);
        root.frame();
        check(!measure->isEnabled(), "an applied Locate still waits for new Align audio");
    };
    checkAlignMeasure();
    std::array<float, 1024> reference{}, target{};
    const auto matchedSignal = [&](float targetGain) {
        for (std::size_t i = 0; i < reference.size(); ++i) {
            reference[i] = .5f * static_cast<float>(std::sin(
                2. * std::numbers::pi * 16. * static_cast<double>(i) / static_cast<double>(reference.size())));
            target[i] = reference[i] * targetGain;
        }
    };
    const auto writeMatch = [&](float gain, bool both = true) {
        matchedSignal(gain);
        const auto stamp = driver.position();
        const auto frames = static_cast<std::int32_t>(reference.size());
        driver.advance(frames);
        doc->mailbox().publish(driver);
        tap->write(reference.data(), reference.data(), frames, stamp, true, driver.revision());
        if (both)
            secondTap->write(target.data(), target.data(), frames, stamp, true, driver.revision());
        broker->pump();
        root.frame();
    };
    writeMatch(.5f);
    const auto beforeLearn = root.current();
    const auto processCounts = broker->stats();
    focus.learnMatch.onClick();
    const auto held = MixFocusTestAccess::match(focus);
    check(held && held->main == first && held->target == second && held->deltaDb[16] &&
              std::abs(*held->deltaDb[16] - 6.0206f) < .02f && MixFocusTestAccess::hasMatchPath(focus) &&
              MixFocusTestAccess::matchCaption(focus).contains("Focus 72 toward Focus 71"),
          "explicit Learn shows measured target toward Main after coincident calibrated playback");
    const auto afterLearn = broker->stats();
    check(root.current() == beforeLearn && afterLearn.consumers == processCounts.consumers &&
              afterLearn.taps == processCounts.taps && afterLearn.transforms == processCounts.transforms,
          "Learn writes no project edit and adds no analysis source or transform");
    writeMatch(1.f);
    const auto stillHeld = MixFocusTestAccess::match(focus);
    check(held && stillHeld && stillHeld->deltaDb == held->deltaDb,
          "later spectra do not change the learned Match");
    focus.learnMatch.onClick();
    const auto relearned = MixFocusTestAccess::match(focus);
    check(relearned && relearned->deltaDb[16] == 0.f,
          "only another explicit Learn updates the held curve to a new aligned window");
    focus.clearMatch.onClick();
    check(!MixFocusTestAccess::match(focus) && !MixFocusTestAccess::hasMatchPath(focus),
          "Clear Match only removes the held preview");

    const auto positionBeforeLocate = driver.position();
    check(doc->mailbox().post(TransportMailbox::Command::Locate, positionBeforeLocate),
          "queue a same-position Locate while the old spectra are visible");
    focus.learnMatch.onClick();
    check(!MixFocusTestAccess::match(focus),
          "Learn rejects a queued Locate even before an intervening UI frame");
    if (MixFocusTestAccess::match(focus))
        focus.clearMatch.onClick();
    root.frame();
    check(!focus.learnMatch.isEnabled(), "pending Locate disables the Learn control with no new spectrum");

    doc->mailbox().drain(driver);
    root.frame();
    focus.learnMatch.onClick();
    check(!focus.learnMatch.isEnabled() && !MixFocusTestAccess::match(focus),
          "acknowledging a same-position Locate still rejects the retained old spectra");
    if (MixFocusTestAccess::match(focus))
        focus.clearMatch.onClick();

    const auto locateRevision = driver.revision();
    check(doc->mailbox().post(TransportMailbox::Command::Stop) &&
              doc->mailbox().post(TransportMailbox::Command::Play),
          "queue a playback restart after acknowledging the Locate");
    doc->mailbox().drain(driver);
    check(driver.revision() > locateRevision, "playback restarts at a later capture epoch");
    const auto freshStamp = driver.position();
    writeMatch(2.f, false);
    focus.learnMatch.onClick();
    check(!focus.learnMatch.isEnabled() && !MixFocusTestAccess::match(focus),
          "reaching the new epoch on only one channel is insufficient for Match");
    secondTap->write(target.data(), target.data(), static_cast<std::int32_t>(target.size()), freshStamp, true,
                     driver.revision());
    broker->pump();
    root.frame();
    focus.learnMatch.onClick();
    const auto afterLocate = MixFocusTestAccess::match(focus);
    check(focus.learnMatch.isEnabled() && afterLocate && afterLocate->deltaDb[16] &&
              std::abs(*afterLocate->deltaDb[16] + 6.0206f) < .02f,
          "both channels can Learn from identical audible windows in a later epoch than the Locate");

    focus.select(first);
    check(!MixFocusTestAccess::match(focus) && !focus.learnMatch.isEnabled(),
          "choosing Main as the target drops the old proposal");
    focus.select(second);
    focus.learnMatch.onClick();
    secondTap = std::make_shared<engine::ScopeTap>(48000., 1.);
    broker->refreshSources();
    root.frame();
    check(!MixFocusTestAccess::match(focus) && !focus.learnMatch.isEnabled(),
          "a replacement tap with the same track ID discards its previous Match before new audio arrives");

    driver.play(false);
    doc->mailbox().publish(driver);
    focus.scope.setToggleState(false, juce::dontSendNotification);
    root.frame();
    waveform.reset();
    detail.reset();
    focus.setMembers({first, added, second});
    root.frame();
    check(focus.channelIds() == std::vector{first, added, second} && mix.stack.model().shownIndex(added),
          "manual membership is retained without writing a solo");
    {
        focus.select(first);
        const auto muteTarget = activatorTarget(first);
        check(root.addAutomationPoint(first, muteTarget, 0, 0.0, true) &&
                  root.addAutomationPoint(first, muteTarget, textproj::kPPQ, 1.0, true) &&
                  doc->synchronise(),
              "seed track mute automation for Mix View Focus");
        driver.locate(0);
        doc->mailbox().publish(driver);
        root.frame();
        check(!focus.mute.getToggleState(),
              "Mix View Focus shows Active before the mute automation step");
        driver.locate(static_cast<std::int64_t>(std::max(48000.0, doc->mailbox().sampleRate())));
        doc->mailbox().publish(driver);
        root.frame();
        check(focus.mute.getToggleState(),
              "Mix View Focus follows Track Activator mute automation as the playhead crosses it");
        check(doc->ops().undo().ok && doc->ops().undo().ok && doc->synchronise(),
              "restore Mix View Focus fixture before solo test");
        driver.locate(0);
        doc->mailbox().publish(driver);
        root.frame();
    }
    focus.toggleMemberSolo(first);
    root.frame();
    check(!solo(first) && solo(second) && !solo(added) &&
              focus.channelIds() == std::vector{added, second} && focus.mainTrack() == second &&
              !mix.stack.model().shownIndex(first),
          "explicit unsolo removes its row and promotes the first remaining solo over a manual member");
    check(mix.channels.focusMemberLabel(first).isEmpty() && mix.channels.focusMemberLabel(second) == "B" &&
              mix.channels.focusMemberLabel(added) == "A",
          "the browser updates labels to the remaining membership order");
    check(doc->ops().undo().ok && doc->synchronise() && solo(first) && solo(second),
          "Focus unsolo is one ordinary authored undo step");

    check(toggleMix() && !root.state().mixView && solo(first) && solo(second),
          "closing Focus returns to Arrangement without modifying solos");
    check(root.command(AppCommands::ShowChannelEq) && mix.tab() == MixViewPanel::Tab::Stack,
          "the explicit Channel EQ command still opens Stack with two solos");
    docked.removeChildComponent(&root);
    peer.removeFromDesktop();
    rootOwner.reset();
}

void focusOneBarScope(AppCommands &commands, const std::filesystem::path &directory) {
    constexpr int rate = 48000, chunk = 1024;
    constexpr std::int64_t bar = 96000, early = 12000, late = 84000, pulseLength = 600;
    constexpr std::int64_t first = 181, second = 182;
    std::string error;
    auto doc = ProjectDocument::open(directory / "focus-one-bar.adi", true, device::withBuiltinDevices(), error);
    check(doc != nullptr, "one-bar Focus opens its own project fixture");
    if (!doc) return;
    doc->prepare(rate, chunk);
    auto root = std::make_unique<AdiRootComponent>(doc->view(), doc->ops(), doc->mailbox(), commands,
                                                   doc->views(), doc->sessionState(), "focus-one-bar");
    root->afterEdit = [&] { doc->synchronise(); };
    const auto addTrack = [&](std::int64_t id) {
        return root->submitEdit("track.create", {{"id", id}, {"kind", "audio"}, {"name", "One-bar pulse"}},
                                "Create Scope channel");
    };
    const bool created = addTrack(first) && addTrack(second);
    check(created, "one-bar Scope selects two authored audio tracks");
    if (!created) return;

    std::array<int, 2> opens{};
    auto a = std::make_shared<engine::ScopeTap>(rate, .25);
    auto b = std::make_shared<engine::ScopeTap>(rate, .25);
    auto broker = std::make_shared<SharedAnalysis>(
        [&](engine::ScopeSource source, double) -> std::shared_ptr<const engine::ScopeTap> {
            if (source.point != engine::ScopePoint::PostFader || source.device != 0) return {};
            if (source.track == first) { ++opens[0]; return a; }
            if (source.track == second) { ++opens[1]; return b; }
            return {};
        }, [](engine::ScopeSource) {}, SharedAnalysis::Mode::Manual);
    root->sharedAnalysis = broker;

    // Only the actual Focus component is shown. The root supplies the project
    // and transport without creating Info, Together or dock demand.
    UiPeerRoot peer;
    MixFocus focus(*root);
    peer.setSize(940, 460); peer.setVisible(true); peer.addToDesktop(0);
    peer.addAndMakeVisible(focus); focus.setBounds(peer.getLocalBounds());
    focus.setMembers({first, second});
    focus.scope.setToggleState(true, juce::dontSendNotification);
    engine::Transport driver;
    driver.play(true);
    const auto frame = [&] {
        doc->mailbox().publish(driver);
        root->frame();
        focus.frame(SnapshotReader(root->current()));
    };
    frame();
    const SnapshotReader initial(root->current());
    const auto &meters = initial.meters();
    check(root->playing() && root->bpm() == 120. && doc->mailbox().sampleRate() == rate &&
              (meters.empty() || (meters[0].numerator == 4 && meters[0].denominator == 4)) &&
              a->capacity() == 12000 && b->capacity() == 12000 && broker->stats().taps == 2,
          "one-bar Scope runs at 48 kHz, 120 BPM and 4/4 on two quarter-second rings");

    const auto writeUntil = [&](std::int64_t target) {
        std::array<float, chunk> pcmA{}, pcmB{}, rightA{}, rightB{};
        while (driver.position() < target) {
            const auto from = driver.position();
            const auto count = static_cast<std::int32_t>(std::min<std::int64_t>(chunk, target - from));
            for (std::int32_t i = 0; i < count; ++i) {
                const auto sample = (from + i) % bar;
                pcmA[static_cast<std::size_t>(i)] = sample >= early && sample < early + pulseLength ? .75f : 0.f;
                pcmB[static_cast<std::size_t>(i)] = sample >= late && sample < late + pulseLength ? -.625f : 0.f;
                const auto index = static_cast<std::size_t>(i);
                const bool firstBar = from + i < bar;
                rightA[index] = firstBar ? pcmA[index] : -pcmA[index];
                rightB[index] = firstBar ? pcmB[index] : 0.f;
            }
            a->write(pcmA.data(), rightA.data(), count, from, true, driver.revision());
            b->write(pcmB.data(), rightB.data(), count, from, true, driver.revision());
            driver.advance(count);
            broker->pump(); frame();
        }
    };
    writeUntil(late);
    check(!MixFocusTestAccess::sumPulseAt(focus, .875f, -.625f),
          "no late pulse is drawn before that audio arrives");
    writeUntil(bar - 1);
    check(!MixFocusTestAccess::scopeInterval(focus, 0, static_cast<std::size_t>(bar), rate),
          "Scope has no complete bar before its final heard sample");
    writeUntil(bar);
    check(a->oldest() > early + pulseLength && b->oldest() > early + pulseLength,
          "the early pulse has already fallen out of both physical rings");
    check(MixFocusTestAccess::scopeInterval(focus, 0, static_cast<std::size_t>(bar), rate),
          "Focus presents the complete two-second musical bar from its original heard position");
    check(MixFocusTestAccess::sumPulseAt(focus, .125f, .75f) &&
              MixFocusTestAccess::sumPulseAt(focus, .875f, -.625f),
          "the visible summed path keeps its early and late pulses at their positions in the same bar");
    const auto active = broker->stats();
    check(opens == std::array{1, 1} && active.taps == 2 && active.transforms == 0 && active.spectralPlans == 0,
          "one-bar Scope keeps the same two physical taps without a spectrum transform or plan");
    check(active.consumers == 1,
          "a complete bar replaces the two short previews with one grouped reader");
    juce::ComboBox *channels = nullptr;
    for (auto *component : focus.getChildren())
        if (component->getTitle() == "Focus Scope channels") channels = dynamic_cast<juce::ComboBox *>(component);
    check(channels && channels->isVisible() && channels->getText() == "Stereo",
          "Focus Scope defaults to Stereo and exposes the channel selector");
    if (channels) {
        const auto select = [&](FocusScopeChannels view) {
            channels->setSelectedId(static_cast<int>(view), juce::sendNotificationSync);
            frame();
        };
        select(FocusScopeChannels::Mid);
        check(!MixFocusTestAccess::sumPulseAt(focus, .125f, .75f),
              "selecting Mid never presents the old stereo bins as Mid");
        writeUntil(2 * bar);
        check(MixFocusTestAccess::scopeInterval(focus, bar, static_cast<std::size_t>(bar), rate) &&
                  !MixFocusTestAccess::sumPulseAt(focus, .125f, .75f) &&
                  MixFocusTestAccess::sumPulseAt(focus, .875f, -.3125f),
              "Mid cancels opposed stereo and halves a single-sided pulse in the displayed bar");
        check(opens == std::array{1, 1} && broker->stats().taps == 2 && broker->stats().consumers == 1 &&
                  broker->stats().transforms == 0,
              "changing Focus Scope projection keeps the existing grouped reader and taps");
        select(FocusScopeChannels::Left);
        check(channels->getText() == "Left" && MixFocusTestAccess::sumPulseAt(focus, .125f, .75f) &&
                  MixFocusTestAccess::sumPulseAt(focus, .875f, -.625f),
              "Left immediately reuses the captured left lane");
        select(FocusScopeChannels::Right);
        check(channels->getText() == "Right" && MixFocusTestAccess::sumPulseAt(focus, .125f, -.75f) &&
                  !MixFocusTestAccess::sumPulseAt(focus, .875f, -.625f),
              "Right immediately shows only the signed right lane");
        select(FocusScopeChannels::Side);
        check(channels->getText() == "Side" && !MixFocusTestAccess::sumPulseAt(focus, .125f, -.75f),
              "switching to Side clears the old Right lane");
        writeUntil(3 * bar);
        check(MixFocusTestAccess::scopeInterval(focus, 2 * bar, static_cast<std::size_t>(bar), rate) &&
                  MixFocusTestAccess::sumPulseAt(focus, .125f, .75f) &&
                  MixFocusTestAccess::sumPulseAt(focus, .875f, -.3125f),
              "Side preserves opposed signals and halves a single-sided pulse");
        select(FocusScopeChannels::Stereo);
        check(MixFocusTestAccess::sumPulseAt(focus, .125f, .75f) &&
                  MixFocusTestAccess::sumPulseAt(focus, .875f, -.625f),
              "returning to Stereo reuses the same completed bar's stereo columns immediately");
    }
    juce::ComboBox *display = nullptr;
    for (auto *component : focus.getChildren())
        if (component->getTitle() == "Focus Scope display") display = dynamic_cast<juce::ComboBox *>(component);
    check(display != nullptr, "Focus Scope makes its display selector available");
    if (display && channels) {
        focus.select(second);
        display->setSelectedId(5, juce::sendNotificationSync);
        frame();
        check(display->getText() == "Difference" && !MixFocusTestAccess::hasDifference(focus),
              "choosing Difference never shows the previous combined projection");
        writeUntil(4 * bar);
        check(MixFocusTestAccess::hasDifference(focus) &&
                  MixFocusTestAccess::differencePulseAt(focus, .125f, .75f) &&
                  MixFocusTestAccess::differencePulseAt(focus, .875f, .625f),
              "Stereo Difference subtracts the selected channel from starred Main");
        channels->setSelectedId(static_cast<int>(FocusScopeChannels::Right), juce::sendNotificationSync);
        frame();
        check(MixFocusTestAccess::hasDifference(focus) &&
                  MixFocusTestAccess::differencePulseAt(focus, .125f, -.75f) &&
                  !MixFocusTestAccess::differencePulseAt(focus, .875f, .625f),
              "Right Difference reuses the existing Stereo pair projection immediately");
        channels->setSelectedId(static_cast<int>(FocusScopeChannels::Mid), juce::sendNotificationSync);
        frame();
        check(!MixFocusTestAccess::hasDifference(focus),
              "switching to Mid clears the previous Stereo Difference");
        writeUntil(5 * bar);
        check(MixFocusTestAccess::hasDifference(focus) &&
                  !MixFocusTestAccess::differencePulseAt(focus, .125f, .75f) &&
                  MixFocusTestAccess::differencePulseAt(focus, .875f, .3125f),
              "Mid Difference cancels opposed stereo and halves a single-sided difference");
        channels->setSelectedId(static_cast<int>(FocusScopeChannels::Side), juce::sendNotificationSync);
        frame();
        check(!MixFocusTestAccess::hasDifference(focus),
              "Side Difference never reuses the old Mid Difference");
        writeUntil(6 * bar);
        check(MixFocusTestAccess::hasDifference(focus) &&
                  MixFocusTestAccess::differencePulseAt(focus, .125f, .75f) &&
                  MixFocusTestAccess::differencePulseAt(focus, .875f, .3125f),
              "Side Difference projects the signed paired differences before extrema");
        check(opens == std::array{1, 1} && broker->stats().taps == 2 && broker->stats().consumers == 1 &&
                  broker->stats().transforms == 0,
              "Difference adds no tap, consumer or spectrum transform");

        check(doc->mailbox().post(TransportMailbox::Command::Locate, 0), "queue a Difference Locate");
        frame();
        check(!MixFocusTestAccess::hasDifference(focus), "a pending Locate immediately clears the old Difference");
        doc->mailbox().drain(driver);
        frame();
        check(!MixFocusTestAccess::hasDifference(focus),
              "a settled Locate keeps the old Difference hidden until fresh paired audio");
        focus.select(first);
        frame();
        check(!MixFocusTestAccess::hasDifference(focus),
              "selecting starred Main as the other channel leaves Difference without a pair");
    }
    const auto visibleBounds = focus.getBounds();
    focus.setTopLeftPosition(peer.getWidth(), 0);
    check(broker->stats().taps == 0 && broker->stats().consumers == 0,
          "moving the plot fully out of view releases Focus demand before its next frame");
    focus.setBounds(visibleBounds);
    focus.frame(initial);
    check(broker->stats().taps == 2 && !MixFocusTestAccess::aligned(focus),
          "a restored plot waits for new source data instead of reusing the old bar");
    peer.setVisible(false);
    check(broker->stats().taps == 0 && broker->stats().consumers == 0,
          "hiding the one-bar Scope releases its sources immediately");
    peer.removeChildComponent(&focus); peer.removeFromDesktop();
}
void cleanCompressor(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto doc =
        ProjectDocument::open(directory / "clean.adi", true, device::withBuiltinDevices(), error);
    check(doc && doc->addMixFunction(mix::Function::Compressor, 2),
          "real Clean device can be added for component presentation");
    if (!doc)
        return;
    doc->tick(0);
    const auto publication = doc->parameterFeed().current();
    const auto found = std::find_if(publication->begin(), publication->end(), [](const auto &p) {
        return p.uid == "org.adidaw.mix.compressor";
    });
    if (found == publication->end()) {
        check(false, "Clean publication exists");
        return;
    }
    doc->setParameterDemand(doc.get(), {found->id});
    doc->tick(1);
    AdiRootComponent root(doc->view(), doc->ops(), doc->mailbox(), commands, doc->views(),
                          doc->sessionState(), "clean");
    root.setSize(1200, 800);
    UiPeerRoot peer;
    peer.setSize(1200, 800);
    peer.setVisible(true);
    peer.addToDesktop(0);
    peer.addAndMakeVisible(root);
    check(dynamic_cast<UiFakePeer *>(peer.getPeer()), "Clean presentation uses the software peer");
    auto &strip = root.devices;
    strip.setVisible(true);
    strip.publication = [&] { return doc->parameterFeed().current(); };
    strip.functionAvailability = device::mixFunctionAvailability;
    strip.addFunction = [&](mix::Function kind, std::int64_t track) { return doc->addMixFunction(kind, track); };
    strip.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &runtime,
                              std::uint64_t stamp) {
        const auto p = doc->parameterFeed().current();
        return std::any_of(p->begin(), p->end(), [&](const auto &d) {
            return d.id == id && d.runtime.sameInstance(runtime) && d.instance == stamp &&
                   d.available;
        });
    };
    strip.guardedGesture = [&](std::int64_t id, const std::string &parameter,
                               engine::ParamEventKind kind, double value,
                               const engine::DeviceRuntimeToken &runtime, std::uint64_t stamp) {
        return doc->parameterGestureExpected(id, parameter, kind, value, runtime, stamp);
    };
    strip.frame(2);
    check(strip.panels.size() == 1, "Clean creates one native device tab");
    if (strip.panels.size() == 1) {
        auto *panel = strip.panels.front().get();
        check(panel->controls.size() == 8 && panel->title.getTooltip().contains("0 samples"),
              "Clean shows eight live controls and real zero latency");
        check(panel->parameterPages.size() == 1 && panel->parameterPages.front().name == "Clean",
              "Clean has no unavailable style pages");
        if (!panel->controls.empty()) {
            auto *control = panel->controls.front().get();
            control->slider.onDragStart();
            control->slider.setValue(.25, juce::sendNotificationSync);
            control->slider.onDragEnd();
            check(doc->session().instanceFor(found->id)->getParam("0").normalized == .25,
                  "visible Clean control reaches the actual core parameter");
            const bool undo = doc->ops().undo().ok && doc->synchronise();
            doc->tick(2);
            check(undo && std::abs(doc->session().instanceFor(found->id)->getParam("0").normalized -
                                   .7) < 1e-6,
                  "visible Clean drag has one common undo");
        }
    }
    root.arrangement.geometry.selection.track = 2;
    root.command(AppCommands::ToggleMixView);
    root.chooseMixViewTab(1);
    root.mark(DirtySet::All);
    root.frame();
    auto &stack = root.mixViewPanel.stack;
    stack.frameAt(root.reader(), 0);
    const auto item = stack.model().chainRef(2, found->id);
    if (!item.row.valid() || stack.rows().empty())
        std::printf("STACK diagnostic: panel=%d stack=%d rows=%zu scope=%d item=%d/%d area=%d,%d error=%s\n",
          root.mixViewPanel.isVisible(), stack.isVisible(), stack.rows().size(),
          static_cast<int>(stack.model().windowView().channelScope), item.row.valid(),static_cast<int>(item.place),
          stack.getWidth(),stack.getHeight(),root.error().c_str());
    check(stack.model().windowView().channelScope == stack::ChannelScope::AllChannels &&
              item.row.valid() && item.place == stack::ItemPlace::Chain && !stack.rows().empty(),
          "actual Clean device appears in the default All channels Stack row");
    const auto bounds = stack.getBounds();
    bool fits = true;
    for (int width : {320, 480, 816, 1200}) {
        stack.setSize(width, 650);
        fits = fits && !stack.addFunction.getBounds().intersects(stack.search.getBounds()) &&
            stack.getLocalBounds().contains(stack.addFunction.getBounds()) &&
            stack.getLocalBounds().contains(stack.search.getBounds());
    }
    stack.setBounds(bounds);
    check(fits, "Mix View add and search controls stay distinct and inside narrow/wide headers");
    strip.frame(3);
    auto add = menuItems(stack.functionMenu());
    check(stack.addFunction.isVisible() && stack.addFunction.isEnabled() && add.size() == 5 &&
              add[1].ticked && !add[1].enabled && add[0].enabled,
          "Mix View offers a selected-channel add control with present and unavailable capabilities explicit");
    if (add.size() == 5) {
        add[0].action(); doc->tick(3);
        const auto after = doc->parameterFeed().current();
        const auto eq = std::find_if(after->begin(), after->end(), [](const auto &d) { return d.uid == "org.adidaw.mix.eq" && d.track == 2; });
        check(eq != after->end() && !menuItems(strip.functionMenu())[0].ticked && root.arrangement.geometry.selection.track == 2,
              "Mix View adds to its selected channel without selecting or altering the device-strip channel");
        const bool undo = doc->ops().undo().ok && doc->synchronise(); doc->tick(4);
        const auto remaining = doc->parameterFeed().current();
        const bool eqGone = eq != after->end() && std::none_of(remaining->begin(), remaining->end(),
            [&](const auto &d) { return d.id == eq->id; });
        const bool cleanKept = std::any_of(remaining->begin(), remaining->end(),
            [&](const auto &d) { return d.id == found->id && d.uid == "org.adidaw.mix.compressor"; });
        check(undo && eqGone && cleanKept, "one Undo removes only the function added in Mix View");
        root.frame(); stack.frameAt(root.reader(), 1);
        auto expired = menuItems(stack.functionMenu());
        const auto count = doc->store().db().execAndGet("SELECT count(*) FROM devices").getInt();
        stack.cancelInteractions();
        if (expired.size() == 5) expired[0].action();
        check(doc->store().db().execAndGet("SELECT count(*) FROM devices").getInt() == count,
              "cancelled Mix View add menu cannot mutate a later publication");
        auto oldSelection = menuItems(stack.functionMenu());
        root.arrangement.geometry.selection.track = 3; stack.frameAt(root.reader(), 2);
        root.arrangement.geometry.selection.track = 2; stack.frameAt(root.reader(), 3);
        if (oldSelection.size() == 5) oldSelection[0].action();
        check(doc->store().db().execAndGet("SELECT count(*) FROM devices").getInt() == count,
              "selection away and back cannot revive an old Mix View add menu");
    }
    // Drive the actual folded-dot handler using generated component events,
    // not desktop input. Its coordinates come from the presented model geometry.
    strip.submit = [&](const std::string &op, Payload p) { return doc->deviceAction(op, std::move(p)); };
    if (!strip.folded(found->id)) strip.fold(found->id);
    stack.model().setAutoZoom(false, 10);
    const auto refresh = [&] {
        doc->tick(10); root.mark(DirtySet::All); root.frame();
        const auto at = static_cast<stack::TimeMs>(juce::Time::getMillisecondCounterHiRes());
        // A lens transition may leave the row intersecting the viewport with its top clipped.
        // Scroll back before synthesising a click at the visible activator position.
        stack.model().scrollTo(0, at);
        stack.frameAt(root.reader(), at);
    };
    const auto clickDot = [&](std::int64_t id) {
        std::optional<stack::ItemGeo> target;
        stack.model().forEachVisibleRow([&](const auto &row) {
            stack.model().forEachChainItem(row.shown, [&](const auto &item) {
                if (item.ref.device == id && item.pill) target = item;
            });
        });
        if (!target) return false;
        const auto at = stack.listArea().getPosition().toFloat() +
            juce::Point<float>{static_cast<float>(target->x + target->width / 2),
                               static_cast<float>(target->top + look::border) +
                                   look::radiusSmall + static_cast<float>(look::gap) * .5f};
        if (!stack.listArea().contains(at.roundToInt())) return false;
        const auto now = juce::Time::getCurrentTime();
        const juce::MouseEvent event{juce::Desktop::getInstance().getMainMouseSource(), at,
            juce::ModifierKeys::leftButtonModifier, 1.f, 0.f, 0.f, 0.f, 0.f,
            &stack, &stack, now, at, now, 1, false};
        stack.mouseDown(event); stack.mouseUp(event);
        return true;
    };
    const auto enabledInStore = [&](std::int64_t id) -> std::optional<bool> {
        SQLite::Statement query(doc->store().db(), "SELECT enabled FROM devices WHERE id=?");
        query.bind(1, id);
        if (!query.executeStep()) return {};
        return query.getColumn(0).getInt() != 0;
    };
    {
        const auto previousFeed = strip.publication;
        const auto previousSubmit = strip.submit;
        for (const bool playing : {false, true}) {
            auto automated = std::make_shared<ParameterPublication>(*previousFeed());
            for (auto &entry : *automated)
                if (entry.id == found->id) entry.playingEnabled = playing;
            strip.publication = [automated] { return automated; };
            bool toggled = false;
            strip.submit = [&](const std::string &op, Payload p) {
                toggled = op == "device.setEnabled" && p.at("id") == found->id && p.at("enabled") == !playing;
                return toggled;
            };
            refresh();
            std::optional<bool> shown;
            stack.model().forEachVisibleRow([&](const auto &row) {
                stack.model().forEachChainItem(row.shown, [&](const auto &item) {
                    if (item.ref.device == found->id && item.pill) shown = item.enabled;
                });
            });
            check(shown == playing, "SC-820: folded dot shows the automated state");
            check(clickDot(found->id) && toggled, "SC-820: folded dot toggles the sound without deleting the function");
        }
        strip.submit = previousSubmit;
        strip.publication = previousFeed;
    }
    const bool disabled = doc->deviceAction("device.setEnabled", {{"id", found->id}, {"enabled", false}});
    refresh();
    check(disabled && clickDot(found->id) && enabledInStore(found->id) == true,
          "actual folded native dot recovers a bypassed function without removing it");
    refresh();
    const bool removed = clickDot(found->id);
    check(removed && !enabledInStore(found->id), "actual active native dot removes its authored device row");
    const bool restored = doc->ops().undo().ok && doc->synchronise(); refresh();
    const auto restoredParams = doc->parameterFeed().current();
    check(restored && enabledInStore(found->id) == true &&
              std::any_of(restoredParams->begin(), restoredParams->end(), [&](const auto &d) {
                  return d.id == found->id && d.uid == "org.adidaw.mix.compressor";
              }), "one Undo recovers the active function removed by the actual folded dot");
    const auto cleanId = found->id;
    const auto activator = deviceActivatorTarget(*found);
    check(root.addAutomationPoint(2, activator, 0, 0.0, true) && doc->synchronise(),
          "SC-1607: add a Device Activator lane to Clean before the first audio block");
    refresh();
    const auto automated = doc->parameterFeed().current();
    const auto clean = std::find_if(automated->begin(), automated->end(),
                                    [cleanId](const auto &entry) { return entry.id == cleanId; });
    const auto beforeClick = root.current();
    const auto *authored = envelopeOf(*beforeClick, activator).lane;
    check(authored && authored->enabled && clean != automated->end() && clean->enabled && !clean->playingEnabled.has_value(),
          "SC-1607: Clean is enabled and has an active lane but no published playback value");
    if (authored && clean != automated->end()) {
        const auto kept = [&](bool on) {
            refresh();
            return enabledInStore(cleanId) == on && root.current()->findAutomationLane(authored->id);
        };
        const bool bypassed = strip.setEnabledExpected(*clean, false) && kept(false);
        check(bypassed, "SC-1607: the first bypass before playback keeps Clean and its lane");
        if (bypassed) {
            check(clickDot(cleanId) && kept(true), "SC-1607: reactivating Clean keeps its lane");
            check(clickDot(cleanId) && kept(false), "SC-1607: bypassing the overridden Clean keeps its lane");
        }
    }
    peer.removeChildComponent(&root);
    peer.removeFromDesktop();
}
void keyMenus(AppCommands& commands,const std::filesystem::path& directory){
    std::string error;auto document=ProjectDocument::open(directory/"key-menu.adi",true,{},error);
    if(!document){check(false,"key menu component document opens");return;}
    AdiRootComponent root(document->view(),document->ops(),document->mailbox(),commands,document->views(),document->sessionState(),"key-menu");
    root.setSize(960,620);auto publication=std::make_shared<ParameterPublication>();
    auto native=makePanel(44,false,"EQ");native.sidechainChannels=2;publication->push_back(native);
    auto& strip=root.devices;strip.setVisible(true);strip.publication=[&]{return publication;};
    strip.targetCurrent=[&](std::int64_t id,const engine::DeviceRuntimeToken&,std::uint64_t stamp){return id==44 && publication->front().instance==stamp;};
    bool invalidStoredRoute=false;
    // One named vector, filled by push_back and returned by plain if/return. The
    // same lists written as braced temporaries on the two arms of a conditional
    // expression are correct C++, but GCC's -Wdangling-pointer reports the
    // initializer_list array of the untaken arm (an error under -Werror).
    const auto keyChoice=[](std::optional<std::int64_t> from,const char* choiceTap,const char* name,bool current){
        DeviceKeyChoice choice;choice.source=from;choice.tap=choiceTap;choice.name=name;choice.current=current;return choice;
    };
    strip.keyChoices=[&](const DevicePanelData& d){
        std::vector<DeviceKeyChoice> choices;
        if(d.sidechainChannels<=0) {
            if(invalidStoredRoute)choices.push_back(keyChoice(std::nullopt,"post_mixer","None",false));
            return choices;
        }
        choices.push_back(keyChoice(std::nullopt,"post_mixer","None",false));
        choices.push_back(keyChoice(2,"pre_fx","Kick",true));
        choices.push_back(keyChoice(2,"post_fx","Kick",false));
        choices.push_back(keyChoice(2,"post_mixer","Kick",false));
        return choices;
    };
    int actions=0;std::optional<std::int64_t> source;std::string tap;
    strip.setKey=[&](const DevicePanelData& expected,const DeviceKeyChoice& choice){++actions;source=choice.source;tap=choice.tap;return expected.id==44 && expected.instance==publication->front().instance;};
    strip.frame(2);
    const auto submenu=[](const juce::PopupMenu& menu,const char* name){
        for(juce::PopupMenu::MenuItemIterator it(menu);it.next();)if(it.getItem().text==name && it.getItem().subMenu)return *it.getItem().subMenu;
        return juce::PopupMenu{};
    };
    auto menu=strip.panels.front()->commands();auto keys=submenu(menu,"Sidechain Input");auto kick=submenu(keys,"Kick");
    auto items=menuItems(kick);
    check(items.size()==3 && items[0].ticked && !items[1].ticked && !items[2].ticked,"declared key menu shows three actual taps with the current choice ticked");
    if(items.size()==3 && items[2].action)items[2].action();
    check(actions==1 && source==2 && tap=="post_mixer","sidechain menu delegates exact source, tap and runtime to one document command");
    items=menuItems(submenu(strip.panels.front()->commands(),"Sidechain Input"));
    if(!items.empty() && items[0].action)items[0].action();
    check(actions==2 && !source,"None delegates a route removal through the same command");
    {
        DevicePanelData compressor;
        compressor.id=44;
        compressor.instance=publication->front().instance;
        compressor.uid="org.adidaw.builtin.compressor";
        compressor.format="internal";
        compressor.available=true;
        compressor.sidechainChannels=2;
        compressor.records={{.id="12", .name="Sidechain", .text={}, .shape=panel::Shape::Switch},
                            {.id="9", .name="Makeup", .text={}, .shape=panel::Shape::Switch},
                            {.id="13", .name="S/C Gain", .text={}},
                            {.id="14", .name="S/C Mix", .text={}},
                            {.id="15", .name="S/C Listen", .text={}, .shape=panel::Shape::Switch}};
        for(const auto& r:compressor.records) {
            compressor.declared.push_back({r.id,r.name});
            compressor.resolved.entries.push_back({r.id});
        }
        DevicePanelView view(strip,compressor);
        view.setSize(view.widthFor(168),168);
        const auto button=[&](const juce::String& title) -> juce::TextButton* {
            for(auto* child:view.getChildren())
                if(auto* b=dynamic_cast<juce::TextButton*>(child); b && b->getTitle()==title && b->isVisible()) return b;
            return nullptr;
        };
        const auto keyControls=[&](bool active) {
            int found=0;
            for(const auto& c:view.controls) {
                if(c->parameter!="13" && c->parameter!="14" && c->parameter!="15") continue;
                ++found;
                if(!c->isVisible() || !view.getLocalBounds().contains(c->getBounds()) ||
                   c->isEnabled()!=(active || c->parameter=="15")) return false;
                for(const auto& other:view.controls)
                    if(c!=other && c->getBounds().intersects(other->getBounds())) return false;
            }
            return found==3;
        };
        check(keyControls(false),"SC-302: Gain and Mix wait for Sidechain while Listen stays available");
        auto* from=button("Sidechain Input");
        check(from && !from->isEnabled(), "SC-293: Compressor shows its inactive external input");
        compressor.records[0].playing=1.;
        view.present(compressor);
        from=button("Sidechain Input");
        auto* point=button("Sidechain Tap");
        check(keyControls(true) && point && std::all_of(view.controls.begin(),view.controls.end(),[&](const auto& c){
            return (c->parameter!="13" && c->parameter!="14") || (c->getY()>=point->getBottom() &&
                   c->getRight()<=point->getRight());
        }), "SC-302: enabled Gain and Mix fit directly below the tap");
        check(from && from->isEnabled() && from->getButtonText()=="Kick" &&
              point && point->isEnabled() && point->getButtonText()=="Pre FX",
              "SC-293: Compressor names the connected track and its tap");
        check(from && point && point->getY()>=from->getBottom() && !from->getBounds().isEmpty() &&
              view.getLocalBounds().contains(point->getBounds()) &&
              std::none_of(view.controls.begin(),view.controls.end(),[&](const auto& c){
                  return c->isVisible() && (c->getBounds().intersects(from->getBounds()) ||
                                            c->getBounds().intersects(point->getBounds()));
              }), "SC-293: tap under source and both clear of knobs");
        check(std::any_of(view.controls.begin(),view.controls.end(),[](const auto& c){
            return c->parameter=="9" && !c->isEnabled();
        }), "SC-293: automatic Makeup is unavailable with the external detector");
        const auto inputs=menuItems(view.sidechainMenu(DevicePanelView::KeyMenu::Source));
        const auto taps=menuItems(view.sidechainMenu(DevicePanelView::KeyMenu::Tap));
        check(inputs.size()==2 && inputs[0].name=="None" && inputs[1].name=="Kick" && inputs[1].ticked &&
              taps.size()==3 && taps[0].ticked && taps[1].name=="Post FX" && taps[2].name=="Post Mixer",
              "SC-293: source lists a track once and tap offers its three routing points");
        if(taps.size()==3 && taps[1].action) taps[1].action();
        check(actions==3 && source==2 && tap=="post_fx", "SC-293: selecting a tap retains the key track");
        if(inputs.size()==2 && inputs[0].action) inputs[0].action();
        check(actions==4 && !source, "SC-293: on-device None removes the key");
        view.setSize(view.widthFor(90),90);
        check(from && point && view.getLocalBounds().contains(point->getBounds()) &&
              std::all_of(view.controls.begin(), view.controls.end(), [&](const auto &c) {
                  return c->getX() >= from->getRight() && view.getLocalBounds().contains(c->getBounds());
              }), "SC-293: short strips leave room for both the key choosers and the Sidechain switch");
        compressor.records[0].playing=0.;
        view.present(compressor);
        check(from && !from->isEnabled() && from->getButtonText()=="Kick" &&
              std::any_of(view.controls.begin(),view.controls.end(),[](const auto& c){
                  return c->parameter=="9" && c->isEnabled();
              }), "SC-293: disabling Sidechain retains the connection and restores Makeup");
    }
    auto old=menuItems(submenu(submenu(strip.panels.front()->commands(),"Sidechain Input"),"Kick"));
    publication=std::make_shared<ParameterPublication>(*publication);
    publication->front().instance++;
    if(!old.empty() && old[0].action)old[0].action();
    check(actions==4,"retained stale sidechain menu cannot reroute a replacement runtime");
    publication=std::make_shared<ParameterPublication>(*publication);
    publication->front().sidechainChannels=0;strip.frame(2);
    check(menuItems(submenu(strip.panels.front()->commands(),"Sidechain Input")).empty(),"internal-only devices expose no invented external key control");
    invalidStoredRoute=true;
    auto recovery=menuItems(submenu(strip.panels.front()->commands(),"Sidechain Input"));
    if(recovery.size()==1 && recovery[0].action)recovery[0].action();
    check(recovery.size()==1 && recovery[0].name=="None" && actions==5 && !source,"an unavailable stored key exposes only its recovery removal, never fabricated source choices");
}
// The strip redraws only when the document publishes a changed panel, so the route is part of one.
void compressorKeyFollowsSong(AppCommands &commands, const std::filesystem::path &directory) {
    StoreError status{};
    const auto path = directory / "compressor-key.adi";
    auto store = Store::createEmpty(path, status);
    check(bool(store), "compressor key fixture opens");
    if (!store) return;
    store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'master','Main',9),(2,'audio','# Audio',1),"
                     "(3,'audio','Bass',2),(4,'audio','First',0);"
                     "INSERT INTO device_chains(id,track_id,name) VALUES(3,3,'Devices');"
                     "INSERT INTO plugin_refs(id,format,uid,name) VALUES(77,'internal','org.adidaw.builtin.compressor','Compressor');"
                     "INSERT INTO devices(id,chain_id,ord,name,plugin_ref_id) VALUES(30,3,0,'Compressor',77);");
    store.reset();
    std::string error;
    auto document = ProjectDocument::open(path, false, [](const engine::DeviceRequest &, std::string &) {
        auto probe = std::make_unique<KeyProbe>("org.adidaw.builtin.compressor", "12");
        probe->choice = 1.; // Sidechain on
        return probe;
    }, error);
    check(bool(document), "compressor key document opens");
    if (!document) return;
    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands, document->views(),
                          document->sessionState(), "compressor-key");
    root.setSize(1200, 800);
    UiPeerRoot peer;
    peer.setSize(1200, 800);
    peer.setVisible(true);
    peer.addToDesktop(0);
    peer.addAndMakeVisible(root);
    auto &strip = root.devices;
    strip.setVisible(true);
    strip.publication = [&] { return document->parameterFeed().current(); };
    strip.parameterDemand = [&](const void *owner, const auto &ids) { document->setParameterDemand(owner, ids); };
    strip.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &token, std::uint64_t stamp) {
        return document->deviceTargetCurrent(id, token, stamp);
    };
    strip.keyChoices = [&](const DevicePanelData &target) { return document->deviceKeyChoices(target); };
    strip.setKey = [&](const DevicePanelData &target, const DeviceKeyChoice &choice) {
        return document->setDeviceKeyChoice(target, choice);
    };
    std::int64_t now = 0;
    const auto shows = [&](const char *source, const char *tap) {
        document->tick(now += 20);
        strip.frame(3);
        std::string from, point;
        for (const auto &panel : strip.panels)
            for (auto *child : panel->getChildren())
                if (auto *button = dynamic_cast<juce::TextButton *>(child)) {
                    if (button->getTitle() == "Sidechain Input") from = button->getButtonText().toStdString();
                    if (button->getTitle() == "Sidechain Tap") point = button->getButtonText().toStdString();
                }
        if (from != source || point != tap)
            std::fprintf(stderr, "the strip shows '%s', '%s'\n", from.c_str(), point.c_str());
        return from == source && point == tap;
    };
    const auto edit = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return document->ops().submit(std::move(request)).ok && document->synchronise();
    };
    check(shows("Audio From", "Post Mixer"), "SC-293: a Compressor without a key says so");
    const auto target = document->parameterFeed().current()->front();
    const auto still = document->parameterFeed().current();
    document->tick(now += 20);
    check(document->parameterFeed().current() == still, "a tick that changes nothing publishes nothing");
    check(document->setDeviceKey(target, 2, "post_fx") && shows("2 Audio", "Post FX"), "SC-293: a chosen key shows at once");
    check(document->setDeviceKey(target, 2, "pre_fx") && shows("2 Audio", "Pre FX"), "SC-293: so does its new tap");
    check(edit("track.delete", {{"id", 4}}) && shows("1 Audio", "Pre FX"),
          "SC-293: the source takes its new number when a track before it goes");
    check(edit("track.rename", {{"id", 2}, {"name", "Kick"}}) && shows("Kick", "Pre FX"), "SC-293: and its new name");
    check(edit("track.delete", {{"id", 2}}) && shows("Audio From", "Post Mixer"),
          "SC-293: deleting the source clears the key on the strip");
    check(document->ops().undo().ok && document->synchronise() && shows("Kick", "Pre FX"), "SC-293: Undo shows it again");
    check(document->ops().redo().ok && document->synchronise() && shows("Audio From", "Post Mixer"),
          "SC-293: Redo clears it again");
    peer.removeChildComponent(&root);
    peer.removeFromDesktop();
}

#if ADI_WITH_PD
void multibandKeyFollowsSong(AppCommands &commands, const std::filesystem::path &directory) {
    StoreError status{};
    const auto path = directory / "multiband-key.adi";
    auto store = Store::createEmpty(path, status);
    check(bool(store), "SC-293: multiband key fixture opens");
    if (!store) return;
    store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'master','Main',9),(2,'audio','# Audio',1),"
                     "(3,'audio','Bass',2),(4,'audio','First',0);"
                     "INSERT INTO device_chains(id,track_id,name) VALUES(3,3,'Devices');"
                     "INSERT INTO plugin_refs(id,format,uid,name) VALUES(77,'internal','org.adidaw.builtin.multiband-dynamics','Multiband Dynamics');"
                     "INSERT INTO devices(id,chain_id,ord,name,plugin_ref_id) VALUES(30,3,0,'Multiband Dynamics',77);");
    store.reset();
    std::string error;
    auto document = ProjectDocument::open(path, false, device::withBuiltinDevices(), error);
    check(bool(document), "SC-293: multiband key document opens");
    if (!document) return;
    document->tick(0);
    auto *instance = document->session().instanceFor(30);
    check(instance && instance->sidechainInputChannels() == 2 &&
              instance->setParam("35", device::ParamValue::fromNormalized(1.)),
          "SC-293: real Multiband Dynamics advertises stereo sidechain and enables S/C On");
    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands, document->views(),
                          document->sessionState(), "multiband-key");
    root.setSize(1200, 800);
    UiPeerRoot peer;
    peer.setSize(1200, 800);
    peer.setVisible(true);
    peer.addToDesktop(0);
    peer.addAndMakeVisible(root);
    auto &strip = root.devices;
    strip.setVisible(true);
    strip.publication = [&] { return document->parameterFeed().current(); };
    strip.parameterDemand = [&](const void *owner, const auto &ids) { document->setParameterDemand(owner, ids); };
    strip.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &token, std::uint64_t stamp) {
        return document->deviceTargetCurrent(id, token, stamp);
    };
    strip.keyChoices = [&](const DevicePanelData &target) { return document->deviceKeyChoices(target); };
    strip.setKey = [&](const DevicePanelData &target, const DeviceKeyChoice &choice) {
        return document->setDeviceKeyChoice(target, choice);
    };
    std::int64_t now = 0;
    const auto shows = [&](const char *source) {
        document->tick(now += 20);
        strip.frame(3);
        std::string from;
        bool enabled = false;
        for (const auto &panel : strip.panels)
            for (auto *child : panel->getChildren())
                if (auto *button = dynamic_cast<juce::Button *>(child); button && button->getTitle() == "Sidechain Input") {
                    from = button->getButtonText().toStdString();
                    enabled = button->isEnabled();
                }
        return enabled && from == source;
    };
    const auto edit = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return document->ops().submit(std::move(request)).ok && document->synchronise();
    };
    check(shows("Audio From"), "SC-293: Multiband Dynamics on-device chooser starts at Audio From");
    const auto target = document->parameterFeed().current()->front();
    check(document->setDeviceKey(target, 2, "post_fx") && shows("2 Audio"),
          "SC-293: Multiband Dynamics on-device chooser displays the chosen key source");
    check(edit("track.delete", {{"id", 4}}) && shows("1 Audio"),
          "SC-293: Multiband Dynamics chooser follows track renumbering");
    check(edit("track.rename", {{"id", 2}, {"name", "Kick"}}) && shows("Kick"),
          "SC-293: Multiband Dynamics chooser follows track rename");
    check(edit("track.delete", {{"id", 2}}) && shows("Audio From"),
          "SC-293: deleting the key source clears Multiband Dynamics chooser");
    check(document->ops().undo().ok && document->synchronise() && shows("Kick"),
          "SC-293: Undo restores the key source on Multiband Dynamics chooser");
    check(document->ops().redo().ok && document->synchronise() && shows("Audio From"),
          "SC-293: Redo clears the key source on Multiband Dynamics chooser");
    peer.removeChildComponent(&root);
    peer.removeFromDesktop();
}
void glueAndGateKeyFollowsSong(AppCommands &commands, const std::filesystem::path &directory) {
    for (const auto &[uid, label] : std::array<std::pair<const char *, const char *>, 2>{{
             {"org.adidaw.builtin.glue-compressor", "Glue Compressor"},
             {"org.adidaw.builtin.gate", "Gate"}}}) {
        StoreError status{};
        const auto path = directory / (std::string(label) + "-key.adi");
        auto store = Store::createEmpty(path, status);
        check(bool(store), "SC-302: dynamics key fixture opens");
        if (!store) continue;
        store->db().exec(
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'master','Main',9),(2,'audio','Kick',1),(3,'audio','Bass',2);"
            "INSERT INTO device_chains(id,track_id,name) VALUES(3,3,'Devices');"
            "INSERT INTO plugin_refs(id,format,uid,name) VALUES(77,'internal','" + std::string(uid) + "','" + std::string(label) + "');"
            "INSERT INTO devices(id,chain_id,ord,name,plugin_ref_id) VALUES(30,3,0,'" + std::string(label) + "',77);");
        store.reset();
        std::string error;
        auto document = ProjectDocument::open(path, false, device::withBuiltinDevices(), error);
        check(bool(document), "SC-302: dynamics key document opens");
        if (!document) continue;
        document->tick(0);
        auto *instance = document->session().instanceFor(30);
        check(instance && instance->sidechainInputChannels() == 2 &&
                  instance->setParam("9", device::ParamValue::fromNormalized(1.)),
              "SC-302: real Glue Compressor / Gate advertises stereo sidechain and enables Sidechain");
        AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands, document->views(),
                              document->sessionState(), "dynamics-key");
        root.setSize(1200, 800);
        UiPeerRoot peer;
        peer.setSize(1200, 800);
        peer.setVisible(true);
        peer.addToDesktop(0);
        peer.addAndMakeVisible(root);
        auto &strip = root.devices;
        strip.setVisible(true);
        strip.publication = [&] { return document->parameterFeed().current(); };
        strip.parameterDemand = [&](const void *owner, const auto &ids) { document->setParameterDemand(owner, ids); };
        strip.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &token, std::uint64_t stamp) {
            return document->deviceTargetCurrent(id, token, stamp);
        };
        strip.keyChoices = [&](const DevicePanelData &target) { return document->deviceKeyChoices(target); };
        strip.setKey = [&](const DevicePanelData &target, const DeviceKeyChoice &choice) {
            return document->setDeviceKeyChoice(target, choice);
        };
        std::int64_t now = 0;
        const auto shows = [&](const char *source, const char *tap) {
            document->tick(now += 20);
            strip.frame(3);
            std::string from, point;
            for (const auto &panel : strip.panels)
                for (auto *child : panel->getChildren())
                    if (auto *button = dynamic_cast<juce::TextButton *>(child)) {
                        if (button->getTitle() == "Sidechain Input") from = button->getButtonText().toStdString();
                        if (button->getTitle() == "Sidechain Tap") point = button->getButtonText().toStdString();
                    }
            return from == source && point == tap;
        };
        check(shows("Audio From", "Post Mixer"), "SC-302: on-device chooser starts at Audio From / Post Mixer");
        const auto target = document->parameterFeed().current()->front();
        check(document->setDeviceKey(target, 2, "post_fx") && shows("Kick", "Post FX"),
              "SC-302: on-device chooser displays chosen source and tap on Glue Compressor / Gate");
        peer.removeChildComponent(&root);
        peer.removeFromDesktop();
    }
}
#endif

void cleanClipViewAndProgressLabels(AppCommands &commands, const std::filesystem::path &directory) {
    StoreError status{};
    const auto path = directory / "sc472-labels.adi";
    auto store = Store::createEmpty(path, status);
    check(bool(store), "SC-472: clip label fixture opens");
    if (!store) return;
    store->db().exec(
        "INSERT INTO project(id,name) VALUES(1,'SC472');"
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'master','Main',9),(2,'audio','Audio',0);"
        "INSERT INTO media_files(id,hash_blake3,orig_name,rel_path,sample_rate,channels,frames,format) "
        "VALUES(1,'0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef','a.wav','a.wav',48000,2,96000,'wav');"
        "INSERT INTO clips(id,track_id,kind,name,pos_ticks,length_ticks) VALUES(10,2,'audio','Beat',0,15360);"
        "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(10,1,0,96000);");
    store.reset();
    std::string error;
    auto document = ProjectDocument::open(path, false, {}, error);
    check(bool(document), "SC-472: clip label document opens");
    if (!document) return;
    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands, document->views(),
                          document->sessionState(), "sc472");
    root.setSize(1200, 800);
    root.selectClip(10);
    root.clipView.setBounds(0, 0, 1200, 320);
    root.clipView.setVisible(true);
    root.frame();
    check(!root.clipView.sourceTempoFactorBox(true).isEmpty(),
          "SC-472: audio clip view lays out the x2 source-tempo button");
    juce::Image canvas(juce::Image::ARGB, 1200, 320, true);
    juce::Graphics g(canvas);
    adi::uitest::AssertionWatch watch;
    root.clipView.paintEntireComponent(g, true);
    check(watch.count() == 0,
          ("SC-472: painting ClipViewPanel with source tempo x2 triggers no UTF-8/ASCII assertion (" +
           watch.last().toStdString() + ")").c_str());
    const auto isCleanAsciiStage = [&](const std::string &label) {
        if (label.size() < 4 || label.compare(label.size() - 3, 3, "...") != 0)
            return false;
        for (const char raw : label) {
            const auto ch = static_cast<unsigned char>(raw);
            if (ch < 0x20 || ch > 0x7E)
                return false;
        }
        if (false)
                return false;
        adi::uitest::AssertionWatch labelWatch;
        const juce::String direct(label.c_str());
        const juce::String utf8 = juce::String::fromUTF8(label.c_str());
        return labelWatch.count() == 0 && direct == utf8 && direct.toStdString() == label;
    };
    check(isCleanAsciiStage(openReadingProjectLabel()) &&
              openReadingProjectLabel() == "Reading the project..." &&
              isCleanAsciiStage(openLoadingDevicesLabel(2, 5)) &&
              openLoadingDevicesLabel(2, 5) == "Loading devices 2 of 5..." &&
              isCleanAsciiStage(openBuildingGraphLabel()) &&
              openBuildingGraphLabel() == "Building the playback graph...",
          "SC-472: all three project-opening stage labels are clean ASCII without mojibake");
    check(isCleanAsciiStage(saveCancellingLabel()) &&
              isCleanAsciiStage(saveStageLabel(ProjectDocument::SaveProgress::Phase::waitingForRecording)) &&
              isCleanAsciiStage(saveStageLabel(ProjectDocument::SaveProgress::Phase::copying)) &&
              isCleanAsciiStage(saveStageLabel(ProjectDocument::SaveProgress::Phase::relocating)) &&
              isCleanAsciiStage(saveStageLabel(ProjectDocument::SaveProgress::Phase::finishing)) &&
              saveStageLabel(ProjectDocument::SaveProgress::Phase::succeeded).empty(),
          "SC-472: all five project-saving and cancelling stage labels are clean ASCII without mojibake");
}

void browserLargeLibrarySearchSpeed(AppCommands &commands, settings::AppSettings &appSettings, const std::filesystem::path &dir) {
    using Clock = std::chrono::steady_clock;
    using Ms = std::chrono::duration<double, std::milli>;
    std::string error;
    auto document = ProjectDocument::open(dir / "browser-speed-200k.adi", true, {}, error);
    check(document != nullptr, "SC-421: open song for 200,000-sample Browser search check");
    if (!document) return;
    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands, document->views(),
                          document->sessionState(), "browser speed");
    root.setSize(1280, 720);
    auto &browser = root.browser;

    constexpr std::size_t kSamples = 200'000;
    const std::filesystem::path placeRoot = dir / "HugeLibrary";
    LibraryListing listing;
    listing.places.push_back({"User Library", placeRoot, "user-200k", true});
    listing.files.reserve(kSamples);
    static constexpr std::array<const char *, 8> kCategories = {
        "Kick_808", "Snare_Tight", "Hat_Closed", "Bass_Sub",
        "Pad_Warm", "Vocal_Chop", "Perc_Wood", "Lead_Saw"
    };
    for (std::size_t i = 0; i < kSamples; ++i) {
        std::string name;
        if (i >= 150'000 && i < 150'010) {
            name = "Rare_Zither_" + std::to_string(i - 150'000) + ".wav";
        } else {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "Pack_%03zu_%s_%06zu.wav",
                          i % 200, kCategories[i % kCategories.size()], i);
            name = buf;
        }
        const auto folder = placeRoot / ("Pack_" + std::to_string(i % 200));
        listing.files.push_back({name, folder / name, "user-200k", LibraryFile::Kind::Audio,
                                 static_cast<std::uintmax_t>(1000 + (i % 500000)),
                                 static_cast<std::int64_t>(1700000000000000000LL + static_cast<std::int64_t>(i))});
    }
    auto snapshot = std::make_shared<const BrowserLibrarySnapshot>(std::move(listing));
    const auto tSet0 = Clock::now();
    browser.setLibrarySnapshot(snapshot, true);
    const double setMs = Ms(Clock::now() - tSet0).count();

    const auto samplesEntry = std::ranges::find(browser.sidebar(), juce::String("Samples"), &BrowserPanel::Entry::name);
    check(samplesEntry != browser.sidebar().end(), "SC-421: locate Samples category");
    if (samplesEntry == browser.sidebar().end()) return;
    browser.choose(static_cast<int>(samplesEntry - browser.sidebar().begin()));

    const auto typeQuery = [&](const char *text) {
        // The fastest of three: other tests share the machine.
        double best = 0;
        std::size_t rows = 0;
        for (int attempt = 0; attempt < 3; ++attempt) {
            const auto t0 = Clock::now();
            browser.search.setText(text, false);
            browser.search.onTextChange();
            const double ms = Ms(Clock::now() - t0).count();
            best = attempt == 0 ? ms : std::min(best, ms);
            rows = browser.rows().size();
        }
        return std::pair{best, rows};
    };

    const auto [msW, rowsW] = typeQuery("w");
    const auto [msWa, rowsWa] = typeQuery("wa");
    const auto [msWav, rowsWav] = typeQuery("wav");
    const auto [msK, rowsK] = typeQuery("k");
    const auto [msKick, rowsKick] = typeQuery("kick");
    const auto [msKick808, rowsKick808] = typeQuery("kick 808");
    const auto [msRare, rowsRare] = typeQuery("rare zither");
    const auto [msMiss, rowsMiss] = typeQuery("zzznomatch");
    const bool missNotice = rowsMiss == 1 && !browser.rows().empty() && !browser.rows().front().selectable();

    // Also test typing in User Library Place
    const auto userEntry = std::ranges::find(browser.sidebar(), juce::String("User Library"), &BrowserPanel::Entry::name);
    check(userEntry != browser.sidebar().end(), "SC-421: locate User Library Place");
    double msPlaceWav = 0, msPlaceRare = 0;
    std::size_t rowsPlaceWav = 0, rowsPlaceRare = 0;
    if (userEntry != browser.sidebar().end()) {
        browser.choose(static_cast<int>(userEntry - browser.sidebar().begin()));
        std::tie(msPlaceWav, rowsPlaceWav) = typeQuery("wav");
        std::tie(msPlaceRare, rowsPlaceRare) = typeQuery("rare zither");
    }

    // Test typing with Name column sorted descending (first click on Name turns it descending)
    browser.choose(static_cast<int>(samplesEntry - browser.sidebar().begin()));
    const auto nameHeader = browser.columnHeaderArea(BrowserPanel::Column::Name);
    double msSortedWav = 0, msSortedKick = 0;
    std::size_t rowsSortedWav = 0, rowsSortedKick = 0;
    std::string firstSortedWav;
    const auto clickHeader = [&](const juce::Rectangle<int> &area) {
        const auto pos = area.getCentre().toFloat();
        juce::MouseEvent ev(juce::Desktop::getInstance().getMainMouseSource(), pos,
                            juce::ModifierKeys::leftButtonModifier, 0.f, 0.f, 0.f, 0.f, 0.f,
                            &browser, &browser, juce::Time::getCurrentTime(), pos,
                            juce::Time::getCurrentTime(), 1, false);
        browser.mouseDown(ev);
    };
    if (!nameHeader.isEmpty()) {
        clickHeader(nameHeader); // Name descending
        std::tie(msSortedWav, rowsSortedWav) = typeQuery("wav");
        if (!browser.rows().empty() && browser.rows().front().file)
            firstSortedWav = browser.rows().front().file->name;
        std::tie(msSortedKick, rowsSortedKick) = typeQuery("kick");
    }

    // Also test capped search (library.maxResults = 1000), both sorted descending and unsorted
    std::string capErr;
    const bool setCapOk = appSettings.set("library.maxResults", 1000, {}, capErr);
    double msCapSortedWav = 0, msCapWav = 0, msCapKick = 0;
    std::size_t rowsCapSortedWav = 0, rowsCapWav = 0, rowsCapKick = 0;
    std::string firstCapSortedWav;
    if (setCapOk) {
        std::tie(msCapSortedWav, rowsCapSortedWav) = typeQuery("wav");
        if (!browser.rows().empty() && browser.rows().front().file)
            firstCapSortedWav = browser.rows().front().file->name;
        if (!nameHeader.isEmpty())
            clickHeader(nameHeader); // back to ascending
        browser.showColumn(BrowserPanel::Column::Size, true);
        const auto sizeHeader = browser.columnHeaderArea(BrowserPanel::Column::Size);
        if (!sizeHeader.isEmpty()) {
            clickHeader(sizeHeader); // Size ascending
            browser.showColumn(BrowserPanel::Column::Size, false); // restores default unsorted order
        }
        std::tie(msCapWav, rowsCapWav) = typeQuery("wav");
        std::tie(msCapKick, rowsCapKick) = typeQuery("kick");
        (void)appSettings.set("library.maxResults", 0, {}, capErr);
    }

    std::printf(
        "SC-421 UI 200k: set=%.1fms w=%.1fms(%zu) wa=%.1fms(%zu) wav=%.1fms(%zu) "
        "k=%.1fms(%zu) kick=%.1fms(%zu) 'kick 808'=%.1fms(%zu) 'rare zither'=%.1fms(%zu) miss=%.1fms(%zu) "
        "placeWav=%.1fms(%zu) placeRare=%.1fms(%zu) sortedWav=%.1fms(%zu,%s) sortedKick=%.1fms(%zu) "
        "capSortedWav=%.1fms(%zu,%s) capWav=%.1fms(%zu) capKick=%.1fms(%zu)\n",
        setMs, msW, rowsW, msWa, rowsWa, msWav, rowsWav, msK, rowsK, msKick, rowsKick,
        msKick808, rowsKick808, msRare, rowsRare, msMiss, rowsMiss,
        msPlaceWav, rowsPlaceWav, msPlaceRare, rowsPlaceRare,
        msSortedWav, rowsSortedWav, firstSortedWav.c_str(), msSortedKick, rowsSortedKick,
        msCapSortedWav, rowsCapSortedWav, firstCapSortedWav.c_str(), msCapWav, rowsCapWav, msCapKick, rowsCapKick);

    check(rowsW == kSamples && rowsWa == kSamples && rowsWav == kSamples && rowsPlaceWav == kSamples,
          "SC-421: default unlimited library.maxResults (0) keeps all 200,000 matching samples");
    check(rowsRare == 10 && rowsPlaceRare == 10,
          "SC-421: selective search finds all 10 rare needles in Samples and User Library");
    check(missNotice, "SC-421: non-matching search shows the empty-search notice");
    check(rowsSortedWav == kSamples && firstSortedWav == "Rare_Zither_9.wav",
          "SC-421: descending Name sort surfaces the lexicographically largest match first");
    check(setCapOk && rowsCapSortedWav == 1000 && firstCapSortedWav == "Rare_Zither_9.wav" &&
              rowsCapWav == 1000 && rowsCapKick == 1000,
          "SC-421: library.maxResults = 1000 caps broad and sorted searches cleanly");
    check(msW < 600.0 && msWa < 600.0 && msWav < 600.0 && msK < 600.0 && msKick < 300.0 && msKick808 < 300.0 &&
              msRare < 250.0 && msPlaceWav < 600.0 && msPlaceRare < 250.0,
          "SC-421: unsorted Browser typing across 200,000 samples stays responsive");
    check(msSortedWav < 1000.0 && msSortedKick < 400.0 && msCapSortedWav < 800.0 && msCapWav < 150.0 && msCapKick < 150.0,
          "SC-421: sorted and capped Browser typing across 200,000 samples avoids UI freezes");
}

void externalPluginSidechainControls(AppCommands &commands, const std::filesystem::path &directory) {
    // End-to-end SC-302 proof for external plug-ins with an auxiliary stereo sidechain bus:
    // on-device Sidechain Input, Sidechain Tap, S/C Gain (persisted routing.gain_db, scales
    // live KeyGain audio, Undo/Redo, reopen), and S/C Listen (live audition, off in export,
    // auto-cleared on disconnect) — clear of HostedXY and parameter controls.
    struct SidechainProbePlugin final : device::DeviceInstance {
        std::atomic<float> lastKeyPeak{0.0f};
        std::atomic<int> processCalls{0};
        device::DeviceIdentity ident{"clap", "org.test.sc302.extcomp", "ExtComp", "Test", "1.0"};
        device::ParamDescriptor threshold{};
        SidechainProbePlugin() {
            threshold.id = "0";
            threshold.name = "Threshold";
            threshold.defaultValue = device::ParamValue::fromNormalized(0.5);
            threshold.automatable = true;
        }
        const device::DeviceIdentity &identity() const noexcept override { return ident; }
        double threshNorm = 0.5;
        bool loaded() const noexcept override { return true; }
        std::int32_t sidechainInputChannels() const noexcept override { return 2; }
        bool configureSidechain(bool) override { return true; }
        std::int32_t paramCount() const noexcept override { return 1; }
        const device::ParamDescriptor *paramAt(std::int32_t i) const noexcept override {
            return i == 0 ? &threshold : nullptr;
        }
        device::ParamValue getParam(const std::string &id) const noexcept override {
            return id == "0" ? device::ParamValue::fromNormalized(threshNorm) : device::ParamValue{};
        }
        bool setParam(const std::string &id, const device::ParamValue &v) override {
            if (id != "0") return false;
            threshNorm = v.normalized;
            return true;
        }
        void process(const engine::NodeIo &io) noexcept override {
            ++processCalls;
            float keyPeak = 0.0f;
            if (io.sidechain && io.sidechain[0]) {
                for (std::int32_t i = 0; i < io.frames; ++i)
                    keyPeak = std::max(keyPeak, std::abs(io.sidechain[0][io.blockOffset + i]));
            }
            lastKeyPeak.store(keyPeak, std::memory_order_relaxed);
            if (io.out) {
                for (std::int32_t c = 0; c < io.channels; ++c) {
                    if (!io.out[c]) continue;
                    const float *in = io.in && io.in[c] ? io.in[c] + io.blockOffset : nullptr;
                    float *out = io.out[c] + io.blockOffset;
                    for (std::int32_t i = 0; i < io.frames; ++i)
                        out[i] = in ? in[i] * 0.1f : 0.0f;
                }
            }
        }
    };

    struct ConstantSource final : engine::Node {
        float level = 0.0f;
        explicit ConstantSource(float v) : level(v) {}
        const char *name() const noexcept override { return "constant-source"; }
        void process(const engine::NodeIo &io) noexcept override {
            if (!io.out) return;
            for (std::int32_t c = 0; c < io.channels; ++c)
                if (io.out[c]) std::fill_n(io.out[c] + io.blockOffset, io.frames, level);
        }
    };

    StoreError status{};
    const auto path = directory / "sc302-external-plugin.adi";
    auto store = Store::createEmpty(path, status);
    check(bool(store), "SC-302: create external plug-in sidechain project");
    if (!store) return;
    store->db().exec(
        "INSERT INTO project(id,name) VALUES(1,'SC302Ext');"
        "INSERT INTO tracks(id,kind,name,index_in_parent,muted) VALUES(1,'master','Main',9,0),(2,'audio','Kick',0,1),(3,'audio','Bass',1,0);"
        "INSERT INTO mixer_strip(track_id,volume_db,pan) VALUES(1,0,0),(2,0,0),(3,0,0);"
        "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db,pan,pre_fader,enabled) "
        "VALUES(1,'track',2,'track',1,'main',0,0,0,1),(2,'track',3,'track',1,'main',0,0,0,1);"
        "INSERT INTO device_chains(id,track_id) VALUES(2,2),(3,3);"
        "INSERT INTO plugin_refs(id,format,uid,name) VALUES(77,'clap','org.test.sc302.extcomp','ExtComp');"
        "INSERT INTO devices(id,chain_id,ord,name,plugin_ref_id) VALUES(30,3,0,'ExtComp',77);");
    store.reset();

    SidechainProbePlugin *liveProbe = nullptr;
    const auto makeLoader = [&]() -> engine::DeviceLoader {
        return [&](const engine::DeviceRequest &req, std::string &) -> std::unique_ptr<device::DeviceInstance> {
            if (req.ref && req.ref->uid == "org.test.sc302.extcomp") {
                auto inst = std::make_unique<SidechainProbePlugin>();
                liveProbe = inst.get();
                return inst;
            }
            return nullptr;
        };
    };

    ConstantSource kickSource(0.5f);
    ConstantSource bassSource(1.0f);
    std::string error;
    auto document = ProjectDocument::open(path, false, makeLoader(), error);
    check(bool(document) && liveProbe != nullptr, "SC-302: external plug-in sidechain document opens");
    if (!document || !liveProbe) return;
    document->session().setSourcesFor([&](std::int64_t trackId) -> std::vector<engine::Node *> {
        if (trackId == 2) return {&kickSource};
        if (trackId == 3) return {&bassSource};
        return {};
    });
    check(document->session().refresh(document->store()), "SC-302: attach constant audio sources");
    document->tick(0);

    {
    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands, document->views(),
                          document->sessionState(), "sc302-ext");
    root.setSize(1200, 800);
    UiPeerRoot peer;
    peer.setSize(1200, 800);
    peer.setVisible(true);
    peer.addToDesktop(0);
    peer.addAndMakeVisible(root);
    auto &strip = root.devices;
    strip.setVisible(true);
    strip.publication = [&] { return document->parameterFeed().current(); };
    strip.parameterDemand = [&](const void *owner, const auto &ids) { document->setParameterDemand(owner, ids); };
    strip.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &token, std::uint64_t stamp) {
        return document->deviceTargetCurrent(id, token, stamp);
    };
    strip.keyChoices = [&](const DevicePanelData &target) { return document->deviceKeyChoices(target); };
    strip.setKey = [&](const DevicePanelData &target, const DeviceKeyChoice &choice) {
        return document->setDeviceKeyChoice(target, choice);
    };
    strip.setKeyGain = [&](const DevicePanelData &target, double gainDb) {
        return document->setDeviceKeyGain(target, gainDb);
    };
    strip.setKeyListen = [&](const DevicePanelData &target, bool listen) {
        return document->setDeviceSidechainListen(target, listen);
    };

    std::int64_t now = 0;
    const auto refresh = [&] {
        document->tick(now += 20);
        strip.frame(3);
    };
    const auto findButton = [&](const juce::String &title) -> juce::TextButton * {
        for (const auto &panel : strip.panels)
            for (auto *child : panel->getChildren())
                if (auto *b = dynamic_cast<juce::TextButton *>(child); b && b->getTitle() == title && b->isVisible())
                    return b;
        return nullptr;
    };
    const auto findSlider = [&](const juce::String &title) -> juce::Slider * {
        for (const auto &panel : strip.panels)
            for (auto *child : panel->getChildren())
                if (auto *sl = dynamic_cast<juce::Slider *>(child); sl && sl->getTitle() == title && sl->isVisible())
                    return sl;
        return nullptr;
    };
    const auto renderTrackPeak = [&]() {
        constexpr std::int32_t kFrames = 128;
        std::array<float, kFrames> outL{}, outR{};
        float *outs[2] = {outL.data(), outR.data()};
        engine::AudioIo io{};
        io.out = outs;
        io.numOut = 2;
        io.frames = kFrames;
        // Mute Kick main so Main output reflects Bass track alone (Kick feeds Bass via Pre/Post FX key).
        document->session().process(io);
        float peak = 0.0f;
        for (float sample : outL) peak = std::max(peak, std::abs(sample));
        return peak;
    };
    const auto renderNodeExportPeak = [&]() {
        auto *node = document->session().nodeFor(30);
        if (!node) return -1.0f;
        constexpr std::int32_t kFrames = 64;
        std::array<float, kFrames> inL{}, inR{}, keyL{}, keyR{}, outL{}, outR{};
        inL.fill(1.0f); inR.fill(1.0f);
        keyL.fill(1.0f); keyR.fill(1.0f);
        const float *ins[2] = {inL.data(), inR.data()};
        const float *keys[2] = {keyL.data(), keyR.data()};
        float *outs[2] = {outL.data(), outR.data()};
        engine::NodeIo nio{};
        nio.in = ins;
        nio.sidechain = keys;
        nio.out = outs;
        nio.channels = 2;
        nio.frames = kFrames;
        nio.exporting = true;
        node->processActive(nio);
        float peak = 0.0f;
        for (float sample : outL) peak = std::max(peak, std::abs(sample));
        return peak;
    };

    refresh();

    auto *srcBtn = findButton("Sidechain Input");
    auto *tapBtn = findButton("Sidechain Tap");
    auto *gainSlider = findSlider("S/C Gain");
    auto *listenBtn = findButton("S/C Listen");
    check(srcBtn && srcBtn->isEnabled() && srcBtn->getButtonText() == "Audio From",
          "SC-302: external plug-in shows enabled Sidechain Input chooser starting at Audio From");
    check(tapBtn && !tapBtn->isEnabled() && tapBtn->getButtonText() == "Post Mixer",
          "SC-302: external plug-in shows Sidechain Tap disabled until a source is chosen");
    check(gainSlider && !gainSlider->isEnabled() && std::abs(gainSlider->getValue()) < 1e-6,
          "SC-302: external plug-in shows S/C Gain disabled at 0.0 dB before connecting");
    check(listenBtn && !listenBtn->isEnabled() && !listenBtn->getToggleState(),
          "SC-302: external plug-in shows S/C Listen disabled and off before connecting");
    // Ensure zero overlap between sidechain controls and the plug-in's parameter controls.
    bool clearOfParams = !strip.panels.empty() && srcBtn && tapBtn && gainSlider && listenBtn;
    if (clearOfParams) {
        for (const auto &c : strip.panels.front()->controls) {
            if (!c->isVisible()) continue;
            const auto b = c->getBounds();
            if (b.intersects(srcBtn->getBounds()) || b.intersects(tapBtn->getBounds()) ||
                b.intersects(gainSlider->getBounds()) || b.intersects(listenBtn->getBounds()))
                clearOfParams = false;
        }
    }
    check(clearOfParams, "SC-302: external plug-in sidechain controls stay clear of parameter controls");

    // Connect Kick (Post FX) as external plug-in sidechain key.
    auto target = document->parameterFeed().current()->front();
    check(document->setDeviceKey(target, 2, "post_fx"), "SC-302: connect Kick (Post FX) to external plug-in");
    refresh();
    srcBtn = findButton("Sidechain Input");
    tapBtn = findButton("Sidechain Tap");
    gainSlider = findSlider("S/C Gain");
    listenBtn = findButton("S/C Listen");
    check(srcBtn && srcBtn->getButtonText() == "Kick" && tapBtn && tapBtn->isEnabled() &&
              tapBtn->getButtonText() == "Post FX" && gainSlider && gainSlider->isEnabled() &&
              listenBtn && listenBtn->isEnabled(),
          "SC-302: connecting sidechain enables Tap, S/C Gain, and S/C Listen on the external plug-in");

    test::escapeSliders(document->store(), document.get(), check, {{"Sidechain gain", gainSlider, gainSlider}});
    check(document->store().db().execAndGet("SELECT gain_db FROM routing WHERE kind='sidechain' AND dst_id=30")
              .getDouble() == 0., "Escape leaves sidechain routing at unity");
    // Render at 0 dB: plug-in receives key = 0.50, outputs wet = 0.10.
    const float out0 = renderTrackPeak();
    const float key0 = liveProbe->lastKeyPeak.load();
    check(std::abs(key0 - 0.5f) < 0.02f && std::abs(out0 - 0.1f) < 0.02f,
          "SC-302: 0 dB sidechain delivers 0.50 key to external plug-in and renders 0.10 wet output");

    // Drive S/C Gain via the UI slider to +6.0 dB (~2.0x linear -> key ~1.00).
    gainSlider->setValue(6.0, juce::sendNotificationSync);
    refresh();
    const float outPlus6 = renderTrackPeak();
    const float keyPlus6 = liveProbe->lastKeyPeak.load();
    const double dbPlus6 = document->store().db()
                               .execAndGet("SELECT gain_db FROM routing WHERE kind='sidechain' AND dst_id=30")
                               .getDouble();
    check(std::abs(dbPlus6 - 6.0) < 1e-3 && std::abs(keyPlus6 - 0.9976f) < 0.03f && std::abs(outPlus6 - 0.1f) < 0.02f,
          "SC-302: UI S/C Gain (+6.0 dB) persists routing.gain_db and scales live external key audio by +6 dB");

    // Drive S/C Gain to -6.0 dB (~0.5x linear -> key ~0.25), then Undo back to +6.0 dB, Undo to 0 dB, Redo to +6.0 dB.
    gainSlider->setValue(-6.0, juce::sendNotificationSync);
    refresh();
    (void)renderTrackPeak();
    const float keyMinus6 = liveProbe->lastKeyPeak.load();
    check(std::abs(keyMinus6 - 0.2506f) < 0.02f,
          "SC-302: UI S/C Gain (-6.0 dB) attenuates live external key audio to ~0.25");
    check(document->ops().undo().ok, "SC-302: Undo S/C Gain from -6.0 dB back to +6.0 dB");
    refresh();
    (void)renderTrackPeak();
    check(std::abs(gainSlider->getValue() - 6.0) < 1e-3 && std::abs(liveProbe->lastKeyPeak.load() - 0.9976f) < 0.03f,
          "SC-302: Undo restores both UI S/C Gain slider and live audio key amplitude to +6.0 dB");

    // Toggle S/C Listen ON via the UI button: hears the +6 dB scaled key (~1.00) on Main, zero Undo steps added.
    const auto headBeforeListen = History(document->store()).head();
    listenBtn->onClick();
    refresh();
    const float outListenPlus6 = renderTrackPeak();
    const float outExportWhileListen = renderNodeExportPeak();
    check(listenBtn->getToggleState() && History(document->store()).head() == headBeforeListen,
          "SC-302: S/C Listen toggles on without adding an Undo step");
    check(std::abs(outListenPlus6 - 0.9976f) < 0.03f,
          "SC-302: S/C Listen plays the gain-scaled external sidechain key directly on Main");
    check(std::abs(outExportWhileListen - 0.1f) < 0.02f,
          "SC-302: offline export ignores live S/C Listen audition and renders the plug-in's wet output");

    // Toggle S/C Listen OFF: restores normal plug-in wet output (0.10).
    listenBtn->onClick();
    refresh();
    check(!listenBtn->getToggleState() && std::abs(renderTrackPeak() - 0.1f) < 0.02f,
          "SC-302: turning S/C Listen off restores the external plug-in's wet output");

    // Reopen the project and verify S/C Gain (+6.0 dB) persisted.
    peer.removeChildComponent(&root);
    peer.removeFromDesktop();
    }
    document.reset();
    auto reopened = ProjectDocument::open(path, false, makeLoader(), error);
    check(bool(reopened), "SC-302: reopen project with external plug-in sidechain gain");
    if (reopened) {
        reopened->tick(0);
        const auto &routes = reopened->parameterFeed().current()->front().keyRoutes;
        check(routes.size() == 1 && std::abs(routes.front().gainDb - 6.0) < 1e-3,
              "SC-302: reopened project retains external plug-in S/C Gain (+6.0 dB) in parameter publication");
        // Verify disconnecting sidechain clears S/C Listen automatically.
        const auto rt = reopened->parameterFeed().current()->front();
        check(reopened->setDeviceSidechainListen(rt, true) && reopened->session().deviceSidechainListen(30) &&
                  reopened->setDeviceKey(rt, std::nullopt, "post_mixer") &&
                  !reopened->session().deviceSidechainListen(30),
              "SC-302: disconnecting external sidechain automatically turns off S/C Listen");
    }
}

void stackKeyboardNavigationAndFocusSync(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto document = ProjectDocument::open(directory / "stack-keyboard-nav.adi", true, device::withBuiltinDevices(), error);
    check(document != nullptr &&
              document->insertBuiltin("org.adidaw.builtin.pitch", 2, {}) &&
              document->insertBuiltin("org.adidaw.builtin.scale", 2, {}) &&
              document->insertBuiltin("org.adidaw.builtin.velocity", 2, {}),
          "Stack keyboard fixture opens with three devices on track 2");
    if (!document) return;
    const auto chainIds = [&](std::int64_t track) {
        std::vector<std::int64_t> ids;
        SQLite::Statement q(document->store().db(),
            "SELECT d.id FROM devices d JOIN device_chains c ON c.id=d.chain_id WHERE c.track_id=? ORDER BY d.ord,d.id");
        q.bind(1, track);
        while (q.executeStep()) ids.push_back(q.getColumn(0).getInt64());
        return ids;
    };
    const auto initial = chainIds(2);
    check(initial.size() == 3, "track 2 starts with three built-in devices");
    if (initial.size() != 3) return;
    const auto devA = initial[0], devB = initial[1], devC = initial[2];

    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands,
                          document->views(), document->sessionState(), "stack-keyboard-nav");
    root.afterEdit = [&] { document->synchronise(); };
    root.devices.publication = [&] { return document->parameterFeed().current(); };
    root.devices.parameterDemand = [&](const void *owner, const auto &ids) { document->setParameterDemand(owner, ids); };
    root.devices.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &token, std::uint64_t stamp) {
        return document->deviceTargetCurrent(id, token, stamp);
    };
    root.devices.submit = [&](const std::string &op, Payload payload) {
        return document->deviceAction(op, std::move(payload));
    };

    UiPeerRoot peer;
    // Fit both expanded tiles in the chain at the same time.
    peer.setBounds(0, 0, 2400, 1000);
    peer.setVisible(true);
    peer.addToDesktop(0);
    peer.addAndMakeVisible(root);
    root.setBounds(peer.getLocalBounds());

    auto &stack = root.mixViewPanel.stack;
    stack::TimeMs clock = 100;
    stack.clock = [&] { return clock; };
    root.arrangement.geometry.selection.track = 2;
    root.chooseMixViewTab(static_cast<int>(MixViewPanel::Tab::Stack));
    root.setMixView(true, false);
    stack.model().setChannelScope(stack::ChannelScope::AllChannels, clock);
    stack.model().setAutoZoom(false, clock);
    stack.model().setBaseHeight(136, clock);
    root.state().foldedDevices.insert(devB);
    const auto refresh = [&] {
        document->tick(clock += 20);
        root.frame();
        stack.frameAt(root.reader(), clock);
    };
    refresh();

    const auto findTile = [&](std::int64_t id) -> DevicePanelView * {
        const auto walk = [&](const auto &self, juce::Component &parent) -> DevicePanelView * {
            if (auto *panel = dynamic_cast<DevicePanelView *>(&parent); panel && panel->id == id)
                return panel;
            for (auto *child : parent.getChildren())
                if (auto *found = self(self, *child)) return found;
            return nullptr;
        };
        return walk(walk, stack);
    };
    juce::Component::SafePointer<DevicePanelView> tileA(findTile(devA));
    const juce::Component::SafePointer<DevicePanelView> tileC(findTile(devC));
    auto *hostPeer = peer.getPeer();
    check(tileA != nullptr && findTile(devB) == nullptr && tileC != nullptr && hostPeer != nullptr,
          "Stack renders unfolded tiles A and C beside folded pill B");
    if (!tileA || !tileC || !hostPeer) {
        peer.removeChildComponent(&root); peer.removeFromDesktop();
        return;
    }

    tileA->grabKeyboardFocus();
    check(tileA->hasKeyboardFocus(true), "tile A starts with JUCE keyboard focus");
    hostPeer->handleKeyPress(juce::KeyPress(juce::KeyPress::rightKey));
    check(stack.model().focus().item.place == stack::ItemPlace::Chain &&
              stack.model().focus().item.device == devB &&
              tileA && !tileA->hasKeyboardFocus(true) && stack.hasKeyboardFocus(false),
          "Right onto folded pill B hands JUCE keyboard focus back to StackTab");

    hostPeer->handleKeyPress(juce::KeyPress(juce::KeyPress::rightKey));
    check(stack.model().focus().item.place == stack::ItemPlace::Chain &&
              stack.model().focus().item.device == devC &&
              tileC && tileC->hasKeyboardFocus(true),
          "second Right crosses folded pill B onto tile C and focuses tile C");

    hostPeer->handleKeyPress(juce::KeyPress(juce::KeyPress::leftKey));
    check(stack.model().focus().item.device == devB && stack.hasKeyboardFocus(false),
          "Left from tile C returns keyboard focus to StackTab on folded pill B");

    hostPeer->handleKeyPress(juce::KeyPress(juce::KeyPress::deleteKey));
    refresh();
    check(chainIds(2) == std::vector<std::int64_t>{devA, devC},
          "Delete on folded pill B deletes pill B rather than the previously focused tile");

    tileA = findTile(devA);
    check(tileA != nullptr, "tile A remains after deleting pill B");
    if (tileA) {
        tileA->grabKeyboardFocus();
        hostPeer->handleKeyPress(juce::KeyPress(juce::KeyPress::downKey));
        check(stack.model().focus().row.track == 3 &&
                  stack.model().focus().item.place == stack::ItemPlace::None &&
                  tileA && !tileA->hasKeyboardFocus(true) && stack.hasKeyboardFocus(false),
              "Down from tile A moves JUCE keyboard focus off tile A onto track 3");
        hostPeer->handleKeyPress(juce::KeyPress(juce::KeyPress::deleteKey));
        refresh();
        check(chainIds(2) == std::vector<std::int64_t>{devA, devC},
              "Delete on track 3 chip does not delete track 2 device A");
    }

    peer.removeChildComponent(&root); peer.removeFromDesktop();
}

void stackClipboardAndSelectionIsolation(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto document = ProjectDocument::open(directory / "stack-clipboard.adi", true, device::withBuiltinDevices(), error);
    check(document != nullptr &&
              document->insertBuiltin("org.adidaw.builtin.pitch", 2, {}) &&
              document->insertBuiltin("org.adidaw.builtin.scale", 2, {}) &&
              document->insertBuiltin("org.adidaw.builtin.velocity", 3, {}) &&
              document->insertBuiltin("org.adidaw.builtin.chord", 3, {}),
          "Stack clipboard fixture opens with two devices on track 2 and two on track 3");
    if (!document) return;
    const auto chainIds = [&](std::int64_t track) {
        std::vector<std::int64_t> ids;
        SQLite::Statement q(document->store().db(),
            "SELECT d.id FROM devices d JOIN device_chains c ON c.id=d.chain_id WHERE c.track_id=? ORDER BY d.ord,d.id");
        q.bind(1, track);
        while (q.executeStep()) ids.push_back(q.getColumn(0).getInt64());
        return ids;
    };
    const auto track2Init = chainIds(2), track3Init = chainIds(3);
    check(track2Init.size() == 2 && track3Init.size() == 2, "both tracks start with two devices");
    if (track2Init.size() != 2 || track3Init.size() != 2) return;
    const auto dev2a = track2Init[0], dev2b = track2Init[1];
    const auto dev3a = track3Init[0], dev3b = track3Init[1];

    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands,
                          document->views(), document->sessionState(), "stack-clipboard");
    root.afterEdit = [&] { document->synchronise(); };
    root.devices.publication = [&] { return document->parameterFeed().current(); };
    root.devices.parameterDemand = [&](const void *owner, const auto &ids) { document->setParameterDemand(owner, ids); };
    root.devices.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &token, std::uint64_t stamp) {
        return document->deviceTargetCurrent(id, token, stamp);
    };
    root.devices.submit = [&](const std::string &op, Payload payload) {
        return document->deviceAction(op, std::move(payload));
    };
    root.devices.removeSelection = [&](std::span<const DevicePanelData> selection) {
        return document->removeDevices(selection);
    };
    std::vector<DeviceCopy> board;
    root.devices.copy = [&](std::int64_t id, bool cut) {
        DeviceCopy copy;
        const bool ok = document->copyDevice(id, copy) &&
                        (!cut || document->deviceAction("device.remove", {{"id", id}}));
        if (ok) {
            board.clear();
            board.push_back(std::move(copy));
        }
        return ok;
    };
    root.devices.paste = [&](std::int64_t track, std::optional<std::int64_t> before) {
        return !board.empty() && document->pasteDevices(board, track, before);
    };
    root.devices.duplicate = [&](std::int64_t id, std::int64_t track, std::optional<std::int64_t> before) {
        DeviceCopy copy;
        return document->copyDevice(id, copy) &&
               document->pasteDevices(std::span(&copy, 1), track, before, ProjectDocument::DevicePaste::Duplicate);
    };
    root.devices.holdsCopy = [&] {
        return !board.empty() && commands.latestClipboardSource() == AppCommands::ClipboardSource::Device;
    };

    UiPeerRoot peer;
    // Fit both expanded tiles in the chain at the same time.
    peer.setBounds(0, 0, 2400, 1000);
    peer.setVisible(true);
    peer.addToDesktop(0);
    peer.addAndMakeVisible(root);
    root.setBounds(peer.getLocalBounds());

    auto &stack = root.mixViewPanel.stack;
    stack::TimeMs clock = 100;
    stack.clock = [&] { return clock; };
    const auto refresh = [&] {
        document->tick(clock += 20);
        root.frame();
        if (stack.isShowing()) stack.frameAt(root.reader(), clock);
    };

    // Multi-select both devices on track 2 in Device View, then switch to docked Mix View Stack.
    root.arrangement.geometry.selection.track = 2;
    root.setMixView(false, false);
    root.showDeviceView();
    refresh();
    check(root.devices.panels.size() == 2, "Device View shows both devices on track 2");
    if (root.devices.panels.size() == 2) {
        const auto clickTitle = [](DevicePanelView &panel, bool shift) {
            const auto pos = panel.title.getLocalBounds().getCentre().toFloat();
            const auto now = juce::Time::getCurrentTime();
            const auto mods = shift ? (juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::shiftModifier)
                                    : juce::ModifierKeys::leftButtonModifier;
            const juce::MouseEvent down{juce::Desktop::getInstance().getMainMouseSource(), pos, mods,
                                        1.f, 0.f, 0.f, 0.f, 0.f, &panel.title, &panel.title, now, pos, now, 1, false};
            panel.mouseDown(down);
            panel.mouseUp(down);
        };
        clickTitle(*root.devices.panels[0], false);
        clickTitle(*root.devices.panels[1], true);
    }

    root.chooseMixViewTab(static_cast<int>(MixViewPanel::Tab::Stack));
    root.setMixView(true, false);
    stack.model().setChannelScope(stack::ChannelScope::AllChannels, clock);
    stack.model().setAutoZoom(false, clock);
    stack.model().setBaseHeight(136, clock);
    refresh();

    const auto findTile = [&](std::int64_t id) -> DevicePanelView * {
        const auto walk = [&](const auto &self, juce::Component &parent) -> DevicePanelView * {
            if (auto *panel = dynamic_cast<DevicePanelView *>(&parent); panel && panel->id == id)
                return panel;
            for (auto *child : parent.getChildren())
                if (auto *found = self(self, *child)) return found;
            return nullptr;
        };
        return walk(walk, stack);
    };

    // Deleting device B in Stack must not delete stale multi-selected device A from hidden Device View,
    // and duplicating device A afterward must read the live publication instead of frozen hidden panels.
    auto *tile2b = findTile(dev2b);
    check(tile2b != nullptr, "Stack renders tile for track 2 device B");
    if (tile2b) {
        tile2b->grabKeyboardFocus();
        check(tile2b->keyPressed(juce::KeyPress(juce::KeyPress::deleteKey)), "Delete acts on focused Stack tile B");
        refresh();
        check(chainIds(2) == std::vector<std::int64_t>{dev2a},
              "stale Device View multi-selection does not delete unselected track 2 device A from Stack");
    }
    stack.model().focusItem(stack.model().chainRef(2, dev2a), clock += 20);
    stack.grabKeyboardFocus();
    check(stack.deviceCommand(AppCommands::Duplicate),
          "Stack Duplicate on track 2 reads live publication instead of stale deleted neighbour in hidden panels");
    refresh();
    const auto track2AfterDup = chainIds(2);
    check(track2AfterDup.size() == 2 && track2AfterDup[0] == dev2a,
          "Stack Duplicate succeeds on Device View's last track after deleting its neighbour");

    // Track 3 is not loaded in hidden DeviceChainStrip::panels: Copy, Duplicate and Paste in Stack must work on track 3.
    stack.model().focusItem(stack.model().chainRef(3, dev3a), clock += 20);
    stack.grabKeyboardFocus();
    check(stack.deviceCommand(AppCommands::Copy) && board.size() == 1 &&
              board.front().insert.value("id", std::int64_t{0}) == dev3a,
          "Stack Copy succeeds on track 3 even when DeviceChainStrip holds another track");

    check(stack.deviceCommand(AppCommands::Duplicate), "Stack Duplicate succeeds on track 3");
    refresh();
    const auto afterDup = chainIds(3);
    check(afterDup.size() == 3 && afterDup[0] == dev3a && afterDup[2] == dev3b,
          "Stack Duplicate inserts immediately after device 3A before device 3B");

    stack.model().focusItem(stack.model().chainRef(3, dev3b), clock += 20);
    check(stack.deviceCommand(AppCommands::Paste), "Stack Paste succeeds before device 3B on track 3");
    refresh();
    const auto afterPaste = chainIds(3);
    check(afterPaste.size() == 4 && afterPaste.back() == dev3b && chainIds(2) == track2AfterDup,
          "Stack Paste inserts on track 3 before device 3B without touching track 2");

    // An explicit Paste for an unknown device ID must never fall back to pasting onto DeviceChainStrip's selectedTrack.
    root.setMixView(false, false);
    root.showDeviceView();
    refresh();
    root.devices.grabKeyboardFocus();
    check(root.devices.endChosen() && !root.devices.clipboard(DeviceChainStrip::Clip::Paste, 999999) &&
              chainIds(2) == track2AfterDup,
          "explicit Paste with a missing device ID refuses instead of pasting onto selectedTrack");

    peer.removeChildComponent(&root); peer.removeFromDesktop();
}

void deviceTextEditorFocusGuards(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto document = ProjectDocument::open(directory / "device-text-guard.adi", true, device::withBuiltinDevices(), error);
    check(document != nullptr && document->insertBuiltin("org.adidaw.builtin.pitch", 2, {}),
          "TextEditor focus guard fixture opens with a device on track 2");
    if (!document) return;
    const auto chainCount = [&] {
        SQLite::Statement q(document->store().db(),
            "SELECT count(*) FROM devices d JOIN device_chains c ON c.id=d.chain_id WHERE c.track_id=2");
        return q.executeStep() ? q.getColumn(0).getInt() : -1;
    };

    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands,
                          document->views(), document->sessionState(), "device-text-guard");
    root.afterEdit = [&] { document->synchronise(); };
    root.devices.publication = [&] { return document->parameterFeed().current(); };
    root.devices.parameterDemand = [&](const void *owner, const auto &ids) { document->setParameterDemand(owner, ids); };
    root.devices.targetCurrent = [&](std::int64_t id, const engine::DeviceRuntimeToken &token, std::uint64_t stamp) {
        return document->deviceTargetCurrent(id, token, stamp);
    };
    root.devices.submit = [&](const std::string &op, Payload payload) {
        return document->deviceAction(op, std::move(payload));
    };
    root.devices.duplicate = [&](std::int64_t id, std::int64_t track, std::optional<std::int64_t> before) {
        DeviceCopy copy;
        return document->copyDevice(id, copy) &&
               document->pasteDevices(std::span(&copy, 1), track, before, ProjectDocument::DevicePaste::Duplicate);
    };

    UiPeerRoot peer;
    peer.setBounds(0, 0, 1200, 720);
    peer.setVisible(true);
    peer.addToDesktop(0);
    peer.addAndMakeVisible(root);
    root.setBounds(peer.getLocalBounds());

    auto &stack = root.mixViewPanel.stack;
    stack::TimeMs clock = 100;
    stack.clock = [&] { return clock; };
    const auto refresh = [&] {
        document->tick(clock += 20);
        root.frame();
        if (stack.isShowing()) stack.frameAt(root.reader(), clock);
    };

    // Device View: focusing a child TextEditor (search) must clear focusedDevice().
    root.arrangement.geometry.selection.track = 2;
    root.setMixView(false, false);
    root.showDeviceView();
    refresh();
    check(root.devices.panels.size() == 1, "Device View renders the device panel");
    if (root.devices.panels.size() == 1) {
        auto &panel = *root.devices.panels.front();
        panel.search.setVisible(true);
        panel.search.setBounds(0, 0, 80, 20);
        panel.search.grabKeyboardFocus();
        check(panel.search.hasKeyboardFocus(true) && !root.devices.focusedDevice().has_value(),
              "DeviceChainStrip::focusedDevice yields when a child TextEditor has keyboard focus");
    }

    // Stack: focusing a child TextEditor (such as a parameter value entry) must clear hasDeviceContext()
    // and prevent StackTab::keyPressed from duplicating or deleting the device.
    root.chooseMixViewTab(static_cast<int>(MixViewPanel::Tab::Stack));
    root.setMixView(true, false);
    stack.model().setChannelScope(stack::ChannelScope::AllChannels, clock);
    stack.model().setAutoZoom(false, clock);
    stack.model().setBaseHeight(136, clock);
    refresh();
    DevicePanelView *tile = nullptr;
    const auto findAny = [&](const auto &self, juce::Component &parent) -> void {
        if (tile) return;
        if (auto *panel = dynamic_cast<DevicePanelView *>(&parent)) {
            tile = panel;
            return;
        }
        for (auto *child : parent.getChildren())
            self(self, *child);
    };
    findAny(findAny, stack);
    check(tile != nullptr, "Stack renders the device tile");
    if (tile) {
        stack.model().focusItem(stack.model().chainRef(2, tile->id), clock += 20);
        juce::TextEditor valueEntry;
        tile->addAndMakeVisible(valueEntry);
        valueEntry.setBounds(0, 0, 60, 20);
        valueEntry.grabKeyboardFocus();
        const bool editorFocused = valueEntry.hasKeyboardFocus(true);
        const bool contextCleared = !stack.hasDeviceContext();
        const bool keyIgnored = !stack.keyPressed(juce::KeyPress('d', juce::ModifierKeys::commandModifier, 0));
        refresh();
        check(editorFocused && contextCleared && keyIgnored && chainCount() == 1,
              "Stack yields device context and shortcuts while a child TextEditor has keyboard focus");
        tile->removeChildComponent(&valueEntry);
    }

    peer.removeChildComponent(&root); peer.removeFromDesktop();
}

void stackShiftWheelMacosHorizontal(AppCommands &commands, const std::filesystem::path &directory) {
    std::string error;
    auto document = ProjectDocument::open(directory / "stack-shift-wheel.adi", true, device::withBuiltinDevices(), error);
    check(document != nullptr &&
              document->insertBuiltin("org.adidaw.builtin.pitch", 2, {}) &&
              document->insertBuiltin("org.adidaw.builtin.scale", 2, {}) &&
              document->insertBuiltin("org.adidaw.builtin.velocity", 2, {}) &&
              document->insertBuiltin("org.adidaw.builtin.chord", 2, {}) &&
              document->insertBuiltin("org.adidaw.builtin.pitch", 2, {}) &&
              document->insertBuiltin("org.adidaw.builtin.scale", 2, {}),
          "Stack Shift+wheel fixture opens with six devices on track 2");
    if (!document) return;

    AdiRootComponent root(document->view(), document->ops(), document->mailbox(), commands,
                          document->views(), document->sessionState(), "stack-shift-wheel");
    root.afterEdit = [&] { document->synchronise(); };
    root.devices.publication = [&] { return document->parameterFeed().current(); };
    root.devices.parameterDemand = [&](const void *owner, const auto &ids) { document->setParameterDemand(owner, ids); };

    UiPeerRoot peer;
    peer.setBounds(0, 0, 1200, 720);
    peer.setVisible(true);
    peer.addToDesktop(0);
    peer.addAndMakeVisible(root);
    root.setBounds(peer.getLocalBounds());

    auto &stack = root.mixViewPanel.stack;
    stack::TimeMs clock = 100;
    stack.clock = [&] { return clock; };
    root.arrangement.geometry.selection.track = 2;
    root.chooseMixViewTab(static_cast<int>(MixViewPanel::Tab::Stack));
    root.setMixView(true, false);
    stack.model().setChannelScope(stack::ChannelScope::AllChannels, clock);
    stack.model().setAutoZoom(false, clock);
    stack.model().setBaseHeight(136, clock);
    document->tick(clock += 20);
    root.frame();
    stack.frameAt(root.reader(), clock);

    DevicePanelView *tile = nullptr;
    const auto findAny = [&](const auto &self, juce::Component &parent) -> void {
        if (tile) return;
        if (auto *panel = dynamic_cast<DevicePanelView *>(&parent)) {
            tile = panel;
            return;
        }
        for (auto *child : parent.getChildren())
            self(self, *child);
    };
    findAny(findAny, stack);
    const auto shown = stack.model().shownIndex(2);
    check(tile != nullptr && shown.has_value() && stack.model().lane(*shown).first == 0 &&
              stack.model().lane(*shown).right,
          "six devices overflow track 2's Stack lane");
    if (tile && shown) {
        const auto pos = tile->getLocalBounds().getCentre().toFloat();
        const auto now = juce::Time::getCurrentTime();
        const juce::MouseEvent ev{juce::Desktop::getInstance().getMainMouseSource(), pos,
                                  juce::ModifierKeys::shiftModifier, 1.f, 0.f, 0.f, 0.f, 0.f,
                                  tile, tile, now, pos, now, 1, false};
        // macOS converts Shift + discrete mouse wheel into non-smooth horizontal deltaX.
        stack.mouseWheelMove(ev, juce::MouseWheelDetails{-.25f, 0.f, false, false, false});
        check(stack.model().lane(*shown).first > 0,
              "Shift + non-smooth horizontal wheel delta scrolls the Stack chain lane");
    }

    peer.removeChildComponent(&root); peer.removeFromDesktop();
}
} // namespace
int main() {
    juce::ScopedJuceInitialiser_GUI init;
    test::TempDirectory temporary("ui_mix_functions", "component");
    settings::AppSettings settings(appdata::App::Daw, temporary.path() / "settings.json");
    AppCommands commands(settings);
    audioDeviceStatus(commands, temporary.path());
    callbackKeys(commands, temporary.path());
    callbackAnalyzerRateChange(temporary.path());
    functions(commands, temporary.path());
    processingIssuePresentation(commands, temporary.path());
    parameterPages(commands, temporary.path());
    stackEqSpectrum(commands, temporary.path());
    stackLimiterReduction(commands, temporary.path());
    focusWorkspace(commands, temporary.path());
    focusOneBarScope(commands, temporary.path());
    cleanCompressor(commands, temporary.path());
    keyMenus(commands, temporary.path());
    compressorKeyFollowsSong(commands, temporary.path());
#if ADI_WITH_PD
    multibandKeyFollowsSong(commands, temporary.path());
    glueAndGateKeyFollowsSong(commands, temporary.path());
#endif

    cleanClipViewAndProgressLabels(commands, temporary.path());
    browserLargeLibrarySearchSpeed(commands, settings, temporary.path());
    externalPluginSidechainControls(commands, temporary.path());
    stackKeyboardNavigationAndFocusSync(commands, temporary.path());
    stackClipboardAndSelectionIsolation(commands, temporary.path());
    deviceTextEditorFocusGuards(commands, temporary.path());
    stackShiftWheelMacosHorizontal(commands, temporary.path());
    std::printf("%d checks, %d failures (software-peer components)\n", checks, failures);
    return failures ? 1 : 0;
}
