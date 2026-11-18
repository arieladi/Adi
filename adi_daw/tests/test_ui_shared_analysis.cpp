// SPDX-License-Identifier: AGPL-3.0-or-later
#include "../src/juce/ui_mix_meter.hpp"
#include "../src/juce/ui_analysis.hpp"
#include "../src/juce/ui_floating.hpp"
#include "../src/juce/ui_mix_analysers.hpp"
#include "adi/ui/snapshot_reader.hpp"
#include "../src/juce/ui_look.hpp"
#include "ui_fake_peer.hpp"
#include "adi/engine/main_loudness.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <limits>
#include <numbers>
#include <vector>

using adi::engine::ScopePoint;
using adi::engine::ScopeTap;
using adi::ui::SharedAnalysis;
using adi::ui::SharedSpectrumView;
namespace adi::ui {
struct SharedSpectrumViewTestAccess {
    static std::size_t offsetCount(const SharedSpectrumView &view) { return view.spectrumProjection_.offsets().size(); }
};
}
namespace {
int checks = 0, failures = 0;
void check(bool value, const char *what) {
    ++checks;
    if (!value) { ++failures; std::printf("FAIL %s\n", what); }
}
class Peer final : public UiFakePeer {
  public:
    explicit Peer(juce::Component &owner) : UiFakePeer(owner) {}
    bool isMinimised() const override { return minimized; }
    bool minimized = false;
};
class Root final : public juce::Component {
  public:
#if JUCE_VERSION >= 0x090005
    juce::ComponentPeer *createNewPeer(const juce::DesktopWindowOptions &) override { fake = new Peer(*this); return fake; }
#else
    juce::ComponentPeer *createNewPeer(int, void *) override { fake = new Peer(*this); return fake; }
#endif
    Peer *fake = nullptr;
};
struct Fixture {
    std::shared_ptr<ScopeTap> tap = std::make_shared<ScopeTap>(48000, SharedAnalysis::kTapSeconds);
    int acquired = 0, released = 0;
    std::shared_ptr<SharedAnalysis> broker = std::make_shared<SharedAnalysis>(
        [this](std::int64_t, ScopePoint) { ++acquired; return tap; },
        [this](std::int64_t, ScopePoint) { ++released; }, SharedAnalysis::Mode::Manual);
    void write(std::int64_t stamp = 0) {
        std::vector<float> samples(1024);
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = .5f * static_cast<float>(std::sin(2 * std::numbers::pi * 16 * static_cast<double>(i) / 1024));
        tap->write(samples.data(), samples.data(), static_cast<std::int32_t>(samples.size()), stamp, true);
    }
};
bool originalRasterPixels(SharedSpectrumView &, const SharedAnalysis::Result &);
void sharingAndVisibility() {
    Fixture f;
    Root root;
    root.setBounds(0, 0, 640, 360);
    SharedSpectrumView full, compact;
    full.setBounds(0, 0, 300, 180);
    compact.setBounds(310, 0, 220, 180);
    full.present(f.broker, 1); compact.present(f.broker, 1);
    full.setVisible(true); compact.setVisible(true);
    full.frame(); compact.frame();
    check(f.acquired == 0 && !full.subscribed() && !compact.subscribed(),
          "offscreen components without a peer acquire no analysis");
    root.setVisible(true);
    root.addToDesktop(0); // Root creates only UiFakePeer: no OS window, display or native input.
    check(root.getPeer() && !root.getPeer()->getNativeHandle(), "test root has only a software peer");
    root.addAndMakeVisible(full); root.addAndMakeVisible(compact);
    full.frame(); compact.frame();
    check(full.subscribed() && compact.subscribed() && f.acquired == 1 &&
          f.broker->stats().domains == 1 && f.broker->stats().consumers == 2,
          "full and boxed components share one compatible analysis domain");
    check(full.status() == SharedSpectrumView::Status::Waiting && !full.snapshot(),
          "unwritten source shows waiting rather than an invented spectrum");
    f.write(); f.broker->pump(); full.frame(); compact.frame();
    check(full.status() == SharedSpectrumView::Status::Ready && full.snapshot() &&
          full.snapshot() == compact.snapshot(), "both components observe the exact immutable result");
    check(full.snapshot() && full.snapshot()->request.point == ScopePoint::PostFader && full.snapshot()->request.fftSize == 1024 &&
          full.snapshot()->request.channel == SharedAnalysis::Channel::Mid &&
          full.snapshot()->request.window == adi::dsp::Window::Hann,
          "full and compact use the declared shared calibration and tap");
    const auto repaints = root.fake->repaints;
    const auto snapshot = compact.snapshot();
    compact.frame();
    check(compact.snapshot() == snapshot && root.fake->repaints == repaints,
          "unchanged publication does not repaint");
    full.setVisible(false);
    check(!full.subscribed() && !full.snapshot() && compact.subscribed() && f.released == 0,
          "hiding the full view preserves boxed demand");
    root.setVisible(false);
    check(!compact.subscribed() && f.released == 1 && f.broker->stats().consumers == 0,
          "ancestor hide releases final demand without waiting for another frame");
    root.setVisible(true);
    compact.frame();
    check(compact.subscribed() && f.acquired == 2, "visible ancestor restores its visible child demand");
    compact.setSize(0, 0);
    check(!compact.subscribed() && f.released == 2, "empty component bounds release demand immediately");
    compact.setBounds(310, 0, 220, 180);
    check(compact.subscribed(), "nonempty visible bounds restore demand");
    compact.setTopLeftPosition(700, 0);
    check(!compact.subscribed() && f.released == 3, "fully clipped component acquires no hidden analysis");
    compact.setTopLeftPosition(310, 0);
    root.fake->minimized = true;
    compact.frame();
    check(!compact.subscribed() && f.released == 4, "a minimized owner releases demand when its frame is polled");
    root.fake->minimized = false;
    compact.frame();
    compact.suspend(true);
    check(!compact.subscribed() && f.released == 5, "owner suspension releases demand even if VBlank stops");
    compact.frame();
    check(!compact.subscribed(), "suspension survives frame calls until owner restores it");
    compact.suspend(false);
    check(compact.subscribed(), "owner restore reacquires only the visible view");
    root.removeChildComponent(&compact);
    check(!compact.subscribed() && f.released == 6, "removing a component from its peer hierarchy releases demand");
}
void sourceAndOwnerLifetime() {
    Fixture f;
    Root root;
    root.setBounds(0, 0, 640, 360); root.setVisible(true); root.addToDesktop(0);
    SharedSpectrumView view;
    view.setBounds(0, 0, 240, 180);
    root.addAndMakeVisible(view);
    view.present(f.broker, 1);
    f.write(); f.broker->pump(); view.frame();
    const auto old = view.snapshot();
    view.present(f.broker, 1);
    check(view.snapshot() == old && f.acquired == 1, "repeated presentation does not recreate a consumer");
    f.broker->refreshSources(true);
    view.frame();
    check(!view.snapshot() && view.status() == SharedSpectrumView::Status::Waiting,
          "seek invalidation clears the displayed source generation");
    f.write(100000); f.broker->pump(); view.frame();
    check(old && view.snapshot() && view.snapshot()->sourceEpoch > old->sourceEpoch,
          "new source generation replaces the displayed snapshot");
    const auto acquiredBeforeTrackChange = f.acquired, releasedBeforeTrackChange = f.released;
    view.present(f.broker, 2);
    check(f.released == releasedBeforeTrackChange + 1 && f.acquired == acquiredBeforeTrackChange + 1 &&
          !view.snapshot() && view.track() == 2,
          "track change releases old demand and cannot show the former track's result");
    f.tap.reset(); f.broker->refreshSources(); view.frame();
    check(view.subscribed() && !view.snapshot() && view.status() == SharedSpectrumView::Status::Unavailable,
          "missing analysis source is explicitly unavailable");
    f.broker->shutdown(); view.frame();
    check(!view.subscribed() && !view.snapshot() && view.status() == SharedSpectrumView::Status::Unavailable,
          "document revocation clears a view retaining the broker");
    view.present({}, 0);
    check(view.status() == SharedSpectrumView::Status::Detached && !view.subscribed(),
          "clearing the document leaves no analysis demand");
}
void parentDestruction() {
    Fixture f;
    Root root;
    root.setBounds(0, 0, 640, 360); root.setVisible(true); root.addToDesktop(0);
    SharedSpectrumView view;
    view.present(f.broker, 1); view.setBounds(0, 0, 240, 180);
    auto parent = std::make_unique<juce::Component>();
    parent->setBounds(0, 0, 300, 200);
    root.addAndMakeVisible(*parent); parent->addAndMakeVisible(view);
    check(view.subscribed(), "nested visible component holds demand");
    parent.reset();
    check(!view.subscribed() && f.released == 1,
          "ancestor destruction safely releases the child without a later frame");
}
void modesSourcesAndFreeze() {
    Fixture f;
    Root root;
    root.setBounds(0, 0, 900, 500); root.setVisible(true); root.addToDesktop(0);
    adi::ui::AnalysisPane pane;
    pane.setBounds(0, 0, 600, 400); root.addAndMakeVisible(pane);
    pane.frame(f.broker, 1, 2);
    check(pane.source() == adi::ui::AnalysisPane::Source::Main && pane.view.track() == 1,
          "analyzer opens on Main, independently of current channel selection");
    SharedSpectrumView compact;
    compact.setBounds(610, 0, 240, 200); root.addAndMakeVisible(compact); compact.present(f.broker, 1);
    pane.setMode(SharedSpectrumView::Mode::Spectrogram);
    f.write(); f.broker->pump(); pane.frame(f.broker, 1, 2); compact.frame();
    check(f.broker->stats().domains == 1 && pane.view.snapshot() == compact.snapshot() &&
          pane.view.snapshot()->columns.size() == 1, "spectrogram and spectrum share the same calibrated transform/publication");
    const auto otherView = compact.snapshot();
    pane.resetButton.onClick(); pane.frame(f.broker, 1, 2); compact.frame();
    check(!pane.view.snapshot() && compact.snapshot() == otherView,
          "Reset clears only this view's interval and waits for a new publication without resetting shared consumers");
    compact.setVisible(false);
    pane.setMode(SharedSpectrumView::Mode::Meters);
    const auto before = f.broker->stats().transforms;
    f.write(1024); f.broker->pump(); pane.frame(f.broker, 1, 2);
    check(pane.view.snapshot() && pane.view.snapshot()->binsDbfs.empty() &&
          f.broker->stats().transforms == before && !pane.channelBox.isEnabled(),
          "meter-only view publishes sample statistics without FFT or misleading spectrum controls");
    const auto frozen = pane.view.snapshot();
    pane.freezeButton.setToggleState(true, juce::dontSendNotification); pane.freezeButton.onClick();
    check(pane.view.frozen() && !pane.view.subscribed() && pane.view.snapshot() == frozen &&
          f.broker->stats().consumers == 0, "Freeze retains one immutable picture and releases all live analysis demand");
    pane.freezeButton.setToggleState(false, juce::dontSendNotification); pane.freezeButton.onClick();
    check(pane.view.subscribed() && !pane.view.snapshot(), "Resume waits for fresh audio instead of replaying hidden history");
    pane.setSource(adi::ui::AnalysisPane::Source::Selected); pane.frame(f.broker, 1, 2);
    check(pane.view.track() == 2 && !pane.view.snapshot(), "explicit Selected source follows current channel identity");
    pane.frame(f.broker, 1, 3);
    check(pane.view.track() == 3 && !pane.view.snapshot(), "selection replacement clears the old channel publication");
    pane.setPoint(ScopePoint::PreFader);
    pane.setMode(SharedSpectrumView::Mode::Scope);
    f.write(2048); f.broker->pump(); pane.frame(f.broker, 1, 3);
    check(pane.view.snapshot() && pane.view.snapshot()->scopeLeft.size() == 1024 &&
          pane.view.snapshot()->request.point == ScopePoint::PreFader, "Scope uses the selected explicit tap and contiguous raw samples");
    int expanded = 0;
    pane.onExpand = [&](std::int64_t track) { expanded = static_cast<int>(track); };
    pane.expandButton.onClick();
    check(expanded == 3, "window action carries exactly the shown channel identity");
    for (const auto mode : {SharedSpectrumView::Mode::Spectrum, SharedSpectrumView::Mode::Scope,
                            SharedSpectrumView::Mode::Meters, SharedSpectrumView::Mode::Phase,
                            SharedSpectrumView::Mode::Spectrogram}) {
        pane.setMode(mode); f.write(4096); f.broker->pump(); pane.frame(f.broker, 1, 3);
        juce::Image image(juce::Image::RGB, 600, 375, true);
        juce::Graphics graphics(image); pane.view.paint(graphics); // software-only component render, never desktop capture
        check(pane.view.snapshot() && pane.view.mode() == mode, "each implemented mode consumes a real publication and paints offscreen");
    }
    root.setVisible(false);
    check(!pane.view.subscribed() && f.broker->stats().consumers == 0, "hiding analyzer controls releases mode demand without a frame");
}
void pendingSourceLease() {
    std::shared_ptr<ScopeTap> tap;
    int releases = 0, resolutions = 0;
    auto broker = std::make_shared<SharedAnalysis>([&](adi::engine::ScopeSource, double) {
        ++resolutions; return tap;
    }, [&](adi::engine::ScopeSource) { ++releases; });
    Root root;
    root.setBounds(0, 0, 640, 360); root.setVisible(true); root.addToDesktop(0);
    SharedSpectrumView view;
    view.setBounds(0, 0, 300, 180); root.addAndMakeVisible(view); view.present(broker, 1);
    view.frame();
    check(view.status() == SharedSpectrumView::Status::Unavailable && resolutions >= 2 &&
          broker->stats().workerPasses == 0, "a pending visible lease resolves on frames without starting unavailable analysis jobs");
    view.setVisible(false);
    check(releases == 1 && broker->stats().consumers == 0,
          "hiding a never-available source releases its pending endpoint lease exactly once");
    view.setVisible(true); view.frame();
    tap = std::make_shared<ScopeTap>(48000, .25);
    view.frame();
    check(view.subscribed() && view.status() == SharedSpectrumView::Status::Waiting,
          "a visible pending source becomes ready for fresh audio without a project edit or another available view");
    view.setVisible(false);
    check(releases == 2 && broker->stats().consumers == 0, "resolved pending source also releases at final demand");
}
void cappedFrozenHistoryAndIdleReset() {
    auto tap = std::make_shared<ScopeTap>(48000, 1.);
    constexpr std::size_t bytes = 513 * sizeof(float);
    auto broker = std::make_shared<SharedAnalysis>([&](std::int64_t, ScopePoint) { return tap; },
        [](std::int64_t, ScopePoint) {}, SharedAnalysis::Mode::Manual, bytes);
    Root root; root.setBounds(0, 0, 400, 340); root.setVisible(true); root.addToDesktop(0);
    SharedSpectrumView live, frozen;
    live.setMode(SharedSpectrumView::Mode::Spectrogram); frozen.setMode(SharedSpectrumView::Mode::Spectrogram);
    // Exactly one raster pixel per hop and one raster pixel per logarithmic row.
    live.setBounds(0, 0, 156, 311); frozen.setBounds(180, 0, 156, 311);
    root.addAndMakeVisible(live); root.addAndMakeVisible(frozen);
    live.present(broker, 1); frozen.present(broker, 1);
    const auto write = [&](int frames, std::int64_t stamp) {
        std::vector<float> samples(static_cast<std::size_t>(frames));
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = .5f * static_cast<float>(std::sin(2 * std::numbers::pi * 16 * static_cast<double>(i) / 1024));
        tap->write(samples.data(), samples.data(), frames, stamp, true);
    };
    write(1024, 0); broker->pump(); live.frame(); frozen.frame(); frozen.freeze(true);
    check(live.snapshot() && live.snapshot() == frozen.snapshot() && broker->stats().historyBytes == bytes,
          "two views and Freeze retain one charged immutable history payload");
    write(256, 1024); broker->pump(); live.frame();
    write(256, 1280); broker->pump(); live.frame();
    check(live.snapshot()->historyLimited && live.snapshot()->historySerial == 3 && live.snapshot()->columns.empty() &&
          frozen.snapshot()->historySerial == 1 && broker->stats().historyBytes == bytes,
          "frozen renderer retention caps live history honestly without overwriting its picture");
    frozen.setVisible(false);
    const auto before = broker->stats();
    broker->pump(); live.frame();
    check(live.snapshot() && !live.snapshot()->historyLimited && live.snapshot()->columns.size() == 1 &&
          live.snapshot()->columns.back().serial == 3 && broker->stats().transforms == before.transforms,
          "hiding the frozen picture frees capacity and resumes a pending hop without source audio or FFT");
    juce::Image image(juce::Image::RGB, 156, 311, true);
    { juce::Graphics graphics(image); live.paint(graphics); }
    bool missingBlank = true, currentVisible = false;
    const auto background = image.getPixelAt(0, 0);
    for (int y = 21; y < 277; ++y) {
        missingBlank = missingBlank && image.getPixelAt(131, y) == background;
        currentVisible = currentVisible || image.getPixelAt(132, y) != background;
    }
    check(missingBlank && currentVisible,
          "software spectrogram leaves the missing hop blank instead of compressing history time");
    check(originalRasterPixels(live, *live.snapshot()), "default capped/gapped raster pixels match the original display law");
    live.clear();
    SharedAnalysis::Request scope{1}; scope.outputs = SharedAnalysis::Scope;
    auto extra = broker->acquire(scope); broker->pump(); live.frame();
    check(!live.snapshot() && live.status() == SharedSpectrumView::Status::Waiting,
          "local Reset cannot redisplay the old interval after an idle output-demand publication");
    const auto idle = broker->stats();
    for (int i = 0; i < 8; ++i) { broker->pump(); live.frame(); }
    check(broker->stats().analysisWindows == idle.analysisWindows && broker->stats().workerPasses == idle.workerPasses,
          "visible idle component frames have no repeated analysis or aggregation");
    extra.reset(); root.setVisible(false);
    check(broker->stats().consumers == 0 && broker->stats().spectralPlans == 0 && broker->stats().historyBytes == 0,
          "hidden analysis and released frozen views leave no spectral plan or history backing");
}
void mainReadoutFormatProjection() {
    adi::engine::MainLoudness meter;
    check(!adi::ui::readMainMeterSnapshot(meter, 1, 48000), "unprepared Main service cannot provide a display snapshot");
    check(meter.prepare(48000, 2) && !adi::ui::readMainMeterSnapshot(meter, 1, 48000),
          "prepared format is not presented before audio adopts its identity");
    std::array<float, 256> samples{}; samples.fill(.25f);
    std::array<float *, 2> output{samples.data(), samples.data()};
    adi::engine::AudioIo io; io.out = output.data(); io.numOut = 2; io.frames = 256;
    meter.process(io);
    const auto first = adi::ui::readMainMeterSnapshot(meter, 1, 48000);
    check(first && first->formatSequence == meter.preparedFormatSequence() &&
          std::isfinite(first->truePeakDb), "Main projection reads the adopted format and existing held true peak");
    check(meter.prepare(44100, 2) && !adi::ui::readMainMeterSnapshot(meter, 1, 44100) &&
          std::isfinite(meter.readout().truePeakDb.load()),
          "old-format held values are suppressed while a new prepared format awaits adoption");
    meter.process({});
    const auto second = adi::ui::readMainMeterSnapshot(meter, 1, 44100);
    check(second && first && second->formatSequence != first->formatSequence &&
          std::isinf(second->momentaryLufs) && std::isinf(second->truePeakDb),
          "new adopted format exposes cleared service values without UI reset or meter processing");
    check(!adi::ui::readMainMeterSnapshot(meter, 0, 44100) &&
          !adi::ui::readMainMeterSnapshot(meter, 1, std::numeric_limits<double>::quiet_NaN()),
          "invalid presentation identity/rate cannot claim Main results");
}
void mainMetersSharedPresentation() {
    Fixture f;
    Root root; root.setBounds(0, 0, 900, 500); root.setVisible(true); root.addToDesktop(0);
    Root floating; floating.setBounds(0, 0, 400, 300); floating.setVisible(true); floating.addToDesktop(0);
    SharedSpectrumView full, info, window;
    full.setBounds(0, 0, 400, 240); info.setBounds(410, 0, 240, 196); window.setBounds(0, 0, 350, 230);
    root.addAndMakeVisible(full); root.addAndMakeVisible(info); floating.addAndMakeVisible(window);
    adi::ui::MainMeterSnapshot values;
    values.track = 1; values.sampleRate = 48000; values.formatSequence = 1;
    values.momentaryLufs = -14.2f; values.shortTermLufs = -15.3f; values.integratedLufs = -16.4f; values.truePeakDb = -.7f;
    int reads = 0; bool ready = true;
    std::shared_ptr<const adi::ui::MainMeterSource> source = std::make_shared<adi::ui::MainMeterSource>(
        adi::ui::MainMeterSource{1, [&]() -> std::optional<adi::ui::MainMeterSnapshot> {
            ++reads;
            if (!ready) return {};
            return values;
        }});
    for (auto *view : {&full, &info, &window}) { view->setMainMeterSource(source); view->present(f.broker, 1); }
    f.write(); f.broker->pump(); full.frame(); info.frame(); window.frame();
    check(reads == 0 && !full.mainMeterSnapshot(), "default Spectrum performs no Main readout callbacks");
    const auto paint = [](SharedSpectrumView &view) {
        juce::Image image(juce::Image::RGB, view.getWidth(), view.getHeight(), true);
        juce::Graphics graphics(image); view.paint(graphics); return image;
    };
    const auto spectrumWithBinding = paint(full);
    full.setMainMeterSource({});
    const auto spectrumWithoutBinding = paint(full);
    bool samePixels = true;
    for (int y = 0; y < full.getHeight(); ++y) for (int x = 0; x < full.getWidth(); ++x)
        samePixels = samePixels && spectrumWithBinding.getPixelAt(x, y) == spectrumWithoutBinding.getPixelAt(x, y);
    check(samePixels, "default Spectrum software image is unchanged by the optional Main binding");
    full.setMainMeterSource(source);
    for (auto *view : {&full, &info, &window}) view->setMode(SharedSpectrumView::Mode::Meters);
    const auto transforms = f.broker->stats().transforms;
    f.write(1024); f.broker->pump(); full.frame(); info.frame(); window.frame();
    check(full.mainMeterSnapshot() == values && info.mainMeterSnapshot() == values && window.mainMeterSnapshot() == values &&
          full.snapshot() == info.snapshot() && info.snapshot() == window.snapshot(),
          "full, boxed Info and floating renderers reuse one supplied Main readout and sample publication");
    check(f.broker->stats().transforms == transforms && f.broker->stats().domains == 1 && f.acquired == 1,
          "Main readouts add no FFT, source cursor or tap to compatible Meters views");
    const auto text = full.mainMeterText();
    check(text.contains("Main aggregate programme / pre-cue") && text.contains("M -14.2") &&
          text.contains("S -15.3") && text.contains("I -16.4 LUFS") && text.contains("TP (held) -0.7 dBTP"),
          "Main text names aggregate pre-cue programme, independent LUFS windows and held dBTP at one decimal");
    (void)paint(full); (void)paint(info); (void)paint(window);
    const int minimisedReads = reads; root.fake->minimized = true; floating.fake->minimized = true;
    full.frame(); info.frame(); window.frame();
    check(reads == minimisedReads && !full.mainMeterSnapshot() && !window.mainMeterSnapshot(),
          "minimised owning windows release Main presentation without invoking its reader");
    root.fake->minimized = false; floating.fake->minimized = false;
    full.frame(); info.frame(); window.frame(); f.write(2048); f.broker->pump(); full.frame(); info.frame(); window.frame();
    const auto beforeFreeze = full.mainMeterSnapshot(); full.freeze(true);
    const int frozenReads = reads; values.integratedLufs = -12.5f;
    full.frame(); check(reads == frozenReads && full.mainMeterSnapshot() == beforeFreeze,
                        "Freeze keeps only a local Main picture without polling or pausing the shared service");
    info.frame(); check(info.mainMeterSnapshot() == values, "another live view keeps reading while its peer is frozen");
    const auto peer = info.mainMeterSnapshot(); full.clear(); full.frame();
    check(!full.mainMeterSnapshot() && info.mainMeterSnapshot() == peer,
          "Reset clears one frozen presentation without altering another view or Main values");
    full.freeze(false); full.frame();
    check(!full.mainMeterSnapshot(), "resume after local clear waits for a new sample interval");
    f.write(3072); f.broker->pump(); full.frame();
    check(full.mainMeterSnapshot() == values, "fresh interval resumes the ongoing held Main measurement");
    info.present(f.broker, 2); f.broker->pump(); const auto selectedReads = reads; info.frame();
    check(reads == selectedReads && !info.mainMeterSnapshot(), "Selected non-Main source never polls or displays Main loudness");
    for (const auto point : {ScopePoint::PreFader, ScopePoint::ChainInput, ScopePoint::DeviceInput, ScopePoint::DeviceOutput}) {
        full.setSource(point, point == ScopePoint::DeviceInput || point == ScopePoint::DeviceOutput ? 12 : 0);
        f.broker->pump(); const int wrongPointReads = reads; full.frame();
        check(reads == wrongPointReads && !full.mainMeterSnapshot(), "non-post-Main/device points cannot display programme loudness");
    }
    full.setSource(ScopePoint::PostFader); f.broker->pump(); full.frame();
    ready = false; full.frame(); check(!full.mainMeterSnapshot(), "unavailable owner projection clears old Main values");
    ready = true; values.formatSequence = 0; full.frame();
    check(!full.mainMeterSnapshot(), "unadopted format sequence cannot present old numeric values");
    values.formatSequence = 2; values.sampleRate = 44100; full.frame();
    check(!full.mainMeterSnapshot(), "readout rate must match the current source publication");
    f.tap = std::make_shared<ScopeTap>(44100, SharedAnalysis::kTapSeconds); f.broker->refreshSources(true);
    f.write(); f.broker->pump(); full.frame();
    // The first owner frame observes the replacement activation. Supply an
    // interval containing post-activation audio before checking its projection.
    f.write(1024); f.broker->pump(); full.frame();
    check(full.mainMeterSnapshot() == values && full.snapshot()->sampleRate == 44100,
          "new source format accepts only its matching adopted Main projection");
    values.momentaryLufs = values.shortTermLufs = values.integratedLufs = values.truePeakDb = -std::numeric_limits<float>::infinity();
    full.frame();
    check(full.mainMeterText().contains("M --") && full.mainMeterText().contains("TP (held) -- dBTP") &&
          !full.mainMeterText().containsIgnoreCase("warming"),
          "negative infinity is shown honestly without claiming silence is necessarily an unwarmed window");
    values.truePeakDb = std::numeric_limits<float>::quiet_NaN(); full.frame();
    check(!full.mainMeterSnapshot(), "invalid readout numbers never leak into the display");
    values.truePeakDb = -.5f; full.frame(); full.freeze(true);
    Fixture replacement;
    replacement.tap = std::make_shared<ScopeTap>(44100, SharedAnalysis::kTapSeconds);
    auto newValues = values;
    newValues.integratedLufs = -20;
    int newReads = 0;
    auto newSource = std::make_shared<adi::ui::MainMeterSource>(adi::ui::MainMeterSource{
        1, [&]() -> std::optional<adi::ui::MainMeterSnapshot> { ++newReads; return newValues; }});
    full.setMainMeterSource(newSource);
    check(full.frozen() && !full.mainMeterSnapshot() && newValues.track == values.track &&
          newValues.sampleRate == values.sampleRate && newValues.formatSequence == values.formatSequence,
          "new document binding invalidates frozen Main values even when all numeric source/format identities match");
    full.present(replacement.broker, 1); full.freeze(false); full.frame();
    check(!full.mainMeterSnapshot(), "document/source replacement cannot retain its old frozen Main numbers");
    replacement.write(); replacement.broker->pump(); full.frame();
    check(full.mainMeterSnapshot() == newValues && newReads == 1,
          "replacement document reads only its new Main identity and owner callback");
    full.freeze(true); newSource.reset(); full.frame();
    check(!full.mainMeterSnapshot(), "revoking the document callback clears a retained frozen Main picture");
    source.reset();
    const int hiddenReads = reads, hiddenNewReads = newReads; root.setVisible(false); floating.setVisible(false);
    full.frame(); info.frame(); window.frame();
    check(reads == hiddenReads && newReads == hiddenNewReads && f.broker->stats().consumers == 0 &&
          replacement.broker->stats().consumers == 0, "hidden full/Info/floating views poll no Main values or analysis");
    full.present({}, 0);
}

void compactAnalyzerDock() {
    Fixture f;
    Root root;
    root.setBounds(0, 0, 520, 620); root.setVisible(true); root.addToDesktop(0);
    adi::ui::AnalysisDock dock;
    root.addAndMakeVisible(dock); dock.setBounds(0, 0, 240, 600);
    dock.frame(f.broker, 1, 2);
    check(dock.source() == 0 && dock.point() == 0 && dock.channel() == 0 &&
              dock.meters.track() == 1 && dock.phase.track() == 1 && dock.spectrum.track() == 1,
          "compact dock starts on Main/Post Mixer with one shared channel convention");
    const auto stats = f.broker->stats();
    check(stats.consumers == 3 && stats.domains == 1 && stats.taps == 1 && f.acquired == 1,
          "stacked meter/phase/spectrum request one compatible domain and tap");
    f.write(); f.broker->pump(); dock.frame(f.broker, 1, 2);
    const auto picture = dock.spectrum.snapshot();
    check(picture && dock.meters.snapshot() == picture && dock.phase.snapshot() == picture &&
              (picture->outputs & (SharedAnalysis::Meters | SharedAnalysis::Phase | SharedAnalysis::Spectrum)) ==
                  (SharedAnalysis::Meters | SharedAnalysis::Phase | SharedAnalysis::Spectrum),
          "all dock layers consume the same published interval and output-mask union");
    bool contained = true;
    const std::array<juce::Component *, 7> controls{&dock.sourceBox, &dock.pointBox, &dock.channelBox, &dock.widthBox,
        &dock.freezeButton, &dock.resetButton, &dock.expandButton};
    for (std::size_t i = 0; i < controls.size(); ++i) {
        contained = contained && dock.getLocalBounds().contains(controls[i]->getBounds());
        for (std::size_t j = i + 1; j < controls.size(); ++j)
            contained = contained && !controls[i]->getBounds().intersects(controls[j]->getBounds());
    }
    check(contained && dock.meters.getBottom() < dock.phase.getY() && dock.phase.getBottom() < dock.spectrum.getY(),
          "compact controls and three labeled projections fit 240 px without overlap");
    dock.setSize(240, 420);
    check(dock.meters.getHeight() >= 104 && dock.phase.getHeight() >= 66 && dock.spectrum.getHeight() >= 66,
          "minimum admitted dock height retains space for Main footer and each existing plot");
    int reads = 0;
    auto source = std::make_shared<adi::ui::MainMeterSource>(adi::ui::MainMeterSource{1,
        [&]() -> std::optional<adi::ui::MainMeterSnapshot> {
            ++reads; return adi::ui::MainMeterSnapshot{1, 48000, 1, -12, -13, -14, -1}; }});
    dock.meters.setMainMeterSource(source); dock.frame(f.broker, 1, 2);
    check(dock.meters.mainMeterSnapshot() && !dock.phase.mainMeterSnapshot() && !dock.spectrum.mainMeterSnapshot() && reads == 1,
          "only the dock meter projects the existing aggregate Main loudness");
    dock.freezeButton.setToggleState(true, juce::dontSendNotification); dock.freezeButton.onClick();
    check(dock.meters.frozen() && dock.phase.frozen() && dock.spectrum.frozen() && f.broker->stats().consumers == 0,
          "dock Freeze releases all three local demands");
    dock.resetButton.onClick();
    check(!dock.meters.snapshot() && !dock.phase.snapshot() && !dock.spectrum.snapshot() && reads == 1,
          "dock Reset clears only its local pictures without invoking Main reset or reads");
    dock.freezeButton.setToggleState(false, juce::dontSendNotification); dock.freezeButton.onClick();
    dock.configure(1, 2, 3, 360); dock.frame(f.broker, 1, 2);
    check(dock.meters.track() == 2 && dock.spectrum.point() == ScopePoint::ChainInput &&
              dock.spectrum.channel() == SharedAnalysis::Channel::Right && !dock.meters.mainMeterSnapshot() && reads == 1,
          "Selected/pre-FX/right shares a new source without Main-only loudness");
    dock.setVisible(false);
    check(f.broker->stats().consumers == 0 && !dock.meters.subscribed() && !dock.phase.subscribed() && !dock.spectrum.subscribed(),
          "hiding dock releases every lease immediately without another frame");
    dock.setVisible(true); dock.frame(f.broker, 1, 2); dock.suspend(true);
    check(f.broker->stats().consumers == 0, "minimizing its owner suspends all dock modes");
    dock.suspend(false); dock.frame(f.broker, 1, 2);
    check(f.broker->stats().consumers == 3 && f.broker->stats().domains == 1, "restoring reacquires one shared dock domain");
    source.reset(); dock.configure(0, 0, 0, 300); dock.frame(f.broker, 1, 2);
    check(!dock.meters.mainMeterSnapshot(), "expired document callback cannot survive in a dock readout");
    dock.frame({}, 0, 0);
    check(f.broker->stats().consumers == 0 && !dock.spectrum.snapshot(), "document replacement releases the old dock publication");
}

juce::Image softwarePicture(SharedSpectrumView &view) {
    juce::Image image(juce::Image::RGB, view.getWidth(), view.getHeight(), true);
    juce::Graphics graphics(image); view.paint(graphics); return image;
}
bool samePixels(const juce::Image &a, const juce::Image &b) {
    if (a.getBounds() != b.getBounds()) return false;
    for (int y = 0; y < a.getHeight(); ++y) for (int x = 0; x < a.getWidth(); ++x)
        if (a.getPixelAt(x, y) != b.getPixelAt(x, y)) return false;
    return true;
}
// Independent pixel oracle for the original ADI rendering law (01992652).
// Fixed view bounds below map one displayed hop/row to one software pixel.
bool originalRasterPixels(SharedSpectrumView &view, const SharedAnalysis::Result &result) {
    const auto image = softwarePicture(view);
    const auto top = std::min(20000., result.sampleRate * .5);
    for (int x = 0; x < 128; ++x) for (int y = 0; y < 256; ++y) {
        auto expected = adi::ui::look::display;
        const auto distance = static_cast<std::uint64_t>(127 - x);
        if (distance <= result.historySerial) {
            const auto serial = result.historySerial - distance;
            for (const auto &column : result.columns) if (column.serial == serial && column.binsDbfs) {
                const int row = 255 - y;
                const auto low = 20. * std::pow(top / 20., static_cast<double>(row) / 256);
                const auto high = 20. * std::pow(top / 20., static_cast<double>(row + 1) / 256);
                const auto first = std::max<std::size_t>(1, static_cast<std::size_t>(low * result.request.fftSize / result.sampleRate));
                const auto last = std::max(first + 1, static_cast<std::size_t>(high * result.request.fftSize / result.sampleRate) + 1);
                float peak = -96;
                for (auto bin = first; bin < std::min(column.binsDbfs->size(), last); ++bin)
                    peak = std::max(peak, (*column.binsDbfs)[bin]);
                const auto index = static_cast<int>(std::clamp((peak + 96.f) / 96.f, 0.f, 1.f) * 255.f);
                const float t = static_cast<float>(index) / 255.f;
                expected = adi::ui::look::display.interpolatedWith(adi::ui::look::value, t)
                    .interpolatedWith(adi::ui::look::accent, std::max(0.f, (t - .7f) / .3f));
            }
        }
        if (image.getPixelAt(x + 5, y + 21) != expected) return false;
    }
    return true;
}
void palettesAndFrozenRaster() {
    using namespace adi::ui;
    check(palettes::count == 47 && palettes::id(0) == "adi" && palettes::find("missing") == 0,
          "palette inventory includes original ADI plus all46 public families with safe fallback");
    bool lookup = true;
    for (std::size_t p = 1; p < palettes::count; ++p) {
        lookup = lookup && palettes::find(palettes::id(p)) == p;
        for (std::size_t q = p + 1; q < palettes::count; ++q) lookup = lookup && palettes::id(p) != palettes::id(q);
        for (int i = 0; i < 256; ++i)
            lookup = lookup && analysisPaletteColour(p, static_cast<std::uint8_t>(i), true) ==
                analysisPaletteColour(p, static_cast<std::uint8_t>(255 - i));
    }
    check(lookup, "every family has stable unique identity and exact reverse table indexing");
    check(palettes::rgb(palettes::find("viridis"), 0) == 0x440154 &&
              palettes::rgb(palettes::find("viridis"), 255) == 0xfde725 &&
              palettes::rgb(palettes::find("gray"), 0) == 0 && palettes::rgb(palettes::find("gray"), 255) == 0xffffff,
          "public viridis and gray endpoints retain their known RGB8 values");
    bool original = true;
    for (int i = -100; i <= 1100; ++i) {
        const float db = -96.f + static_cast<float>(i) * 96.f / 1000.f;
        const auto index = static_cast<std::uint8_t>(std::clamp((db + 96.f) / 96.f, 0.f, 1.f) * 255.f);
        const float t = static_cast<float>(index) / 255.f;
        const auto expected = look::display.interpolatedWith(look::value, t)
            .interpolatedWith(look::accent, std::max(0.f, (t - .7f) / .3f));
        original = original && analysisPaletteColour(0, index) == expected;
    }
    check(original, "default colors preserve the original quantized law for1201 arbitrary dB values and clipping");
    Fixture f;
    Root root; root.setBounds(0, 0, 500, 420); root.setVisible(true); root.addToDesktop(0);
    SharedSpectrumView view; view.setMode(SharedSpectrumView::Mode::Spectrogram);
    root.addAndMakeVisible(view); view.setBounds(0, 0, 156, 311); view.present(f.broker, 1); view.frame();
    bool pixels = true;
    for (int block = 0; block < 4; ++block) {
        f.write(block * 1024); f.broker->pump(); view.frame();
        pixels = pixels && view.snapshot() && originalRasterPixels(view, *view.snapshot());
    }
    check(pixels, "actual default raster pixels match old frequency aggregation/color/gap law across advancing columns");
    const auto snapshot = view.snapshot(); view.freeze(true);
    const auto before = f.broker->stats(); const auto picture = softwarePicture(view);
    view.setPalette("viridis"); const auto colored = softwarePicture(view);
    check(!samePixels(picture, colored) && view.snapshot() == snapshot && view.frozen(),
          "palette selection recolors the existing frozen raster without replacing its measurement");
    view.setPalette("gray", true); const auto gray = softwarePicture(view);
    check(!samePixels(colored, gray) && gray.getPixelAt(5, 21) == look::display,
          "reverse and grayscale recolor valid pixels while missing history remains background");
    view.setPalette("adi");
    check(samePixels(picture, softwarePicture(view)), "returning to original palette restores every frozen displayed pixel");
    for (int i = 0; i < 4; ++i) { view.frame(); (void)softwarePicture(view); }
    const auto after = f.broker->stats();
    check(after.transforms == before.transforms && after.analysisWindows == before.analysisWindows &&
              after.cursorReads == before.cursorReads && after.workerPasses == before.workerPasses &&
              after.domains == before.domains && after.taps == before.taps && after.frameRequests == before.frameRequests &&
              after.historyBytes == before.historyBytes && after.consumers == 0,
          "palette changes/unchanged frozen paints create no FFT, reads, subscriptions or history work");
    view.freeze(false); f.tap = std::make_shared<ScopeTap>(44100, SharedAnalysis::kTapSeconds);
    f.broker->refreshSources(true); f.write(); f.broker->pump(); view.frame();
    f.write(1024); f.broker->pump(); view.frame();
    check(view.snapshot() && view.snapshot()->sampleRate == 44100 && originalRasterPixels(view, *view.snapshot()),
          "format/source epoch replacement removes old pixels and retains default calibration");
    AnalysisPane pane;
    pane.setMode(SharedSpectrumView::Mode::Spectrogram); pane.setPalette("rocket", true);
    check(pane.paletteBox.getNumItems() == 47 && pane.requestedPalette() == "rocket" && pane.reverseButton.getToggleState(),
          "palette menu shows every family and selected/reversed state");
    for (const int width : {240, 332, 500}) {
        pane.setSize(width, 420);
        const std::array<juce::Component *, 10> controls{&pane.modeBox, &pane.sourceBox, &pane.pointBox, &pane.channelBox,
            &pane.paletteBox, &pane.slopeBox, &pane.reverseButton, &pane.freezeButton, &pane.resetButton, &pane.expandButton};
        bool fits = true;
        for (std::size_t i = 0; i < controls.size(); ++i) {
            fits = fits && pane.getLocalBounds().contains(controls[i]->getBounds()) &&
                controls[i]->getBottom() <= pane.view.getY();
            for (std::size_t j = i + 1; j < controls.size(); ++j)
                fits = fits && !controls[i]->getBounds().intersects(controls[j]->getBounds());
        }
        check(fits && pane.view.getHeight() > 250, "analysis controls wrap responsively with useful plot space");
    }
    view.setVisible(false);
    check(f.broker->stats().consumers == 0, "palette-enabled spectrogram still releases hidden demand");
}
void restartedRasterDomain() {
    for (const bool useFreeze : {false, true}) {
        Fixture f;
        Root root; root.setBounds(0, 0, 400, 340); root.setVisible(true); root.addToDesktop(0);
        SharedSpectrumView view; view.setMode(SharedSpectrumView::Mode::Spectrogram);
        root.addAndMakeVisible(view); view.setBounds(0, 0, 156, 311); view.present(f.broker, 1); view.frame();
        f.write(); f.broker->pump(); view.frame();
        const auto first = view.snapshot(); const auto firstImage = softwarePicture(view);
        if (useFreeze) { view.freeze(true); view.freeze(false); }
        else { view.setVisible(false); view.setVisible(true); }
        view.frame(); // renew the sole cursor before supplying fresh audio
        std::array<float, 1024> silence{};
        f.tap->write(silence.data(), silence.data(), static_cast<std::int32_t>(silence.size()), 1024, true);
        f.broker->pump(); view.frame();
        const auto second = view.snapshot();
        check(first && second && first != second && first->sourceEpoch == second->sourceEpoch &&
                  first->revision == second->revision && first->historySerial == second->historySerial &&
                  !first->columns.empty() && !second->columns.empty() &&
                  *first->columns.back().binsDbfs != *second->columns.back().binsDbfs,
              "restarted sole spectrogram domain reuses counters on the same tap but carries fresh different audio");
        check(second && !samePixels(firstImage, softwarePicture(view)) && originalRasterPixels(view, *second),
              "hide or Freeze/Resume cannot reuse old raster pixels when new-domain counters repeat");
    }
}

void writeFrames(Fixture &fixture, int frames, bool parked = false) {
    std::vector<float> samples(static_cast<std::size_t>(frames));
    const auto start = fixture.tap->written();
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = .5f * static_cast<float>(std::sin(2 * std::numbers::pi * 16 *
            static_cast<double>(start + static_cast<std::int64_t>(i)) / 1024));
    fixture.tap->write(samples.data(), samples.data(), frames, parked ? 0 : start, !parked);
}

void freshActionsWithSharedConsumer() {
    for (const auto mode : {SharedSpectrumView::Mode::Spectrum, SharedSpectrumView::Mode::Scope,
                           SharedSpectrumView::Mode::Meters, SharedSpectrumView::Mode::Phase,
                           SharedSpectrumView::Mode::Spectrogram}) {
        for (int action = 0; action < 4; ++action) {
            Fixture f;
            Root root; root.setBounds(0, 0, 400, 340); root.setVisible(true); root.addToDesktop(0);
            auto keeper = f.broker->acquire({1});
            writeFrames(f, 1024, true); f.broker->pump();
            const auto initial = keeper.read(); const auto beforeInitial = f.broker->stats();
            SharedSpectrumView view; view.setMode(mode); view.setBounds(0, 0, 300, 300);
            root.addAndMakeVisible(view); view.present(f.broker, 1);
            f.broker->pump(); view.frame();
            check(initial && view.snapshot() && view.snapshot()->firstSequence == initial->firstSequence &&
                      f.broker->stats().analysisWindows == beforeInitial.analysisWindows &&
                      f.broker->stats().transforms == beforeInitial.transforms,
                  "a new view may reuse a correct compatible initial stopped interval without new audio or FFT");
            const auto picture = view.snapshot();
            if (action == 0) view.freeze(true);
            else if (action == 1) view.setVisible(false);
            else if (action == 3) view.suspend(true);
            writeFrames(f, 255, true); // Entire backlog exists BEFORE the explicit fresh action.
            const auto watermark = f.tap->written();
            if (action == 0) view.freeze(false);
            else if (action == 1) view.setVisible(true);
            else if (action == 2) view.clear();
            else view.suspend(false);
            f.broker->pump(); view.frame();
            check(!view.snapshot() && view.status() == SharedSpectrumView::Status::Waiting && keeper.read(),
                  "Resume, reshow, Clear and unsuspend reject cached or output-republished pre-action intervals");
            const auto idle = f.broker->stats();
            for (int i = 0; i < 3; ++i) { f.broker->pump(); view.frame(); }
            check(!view.snapshot() && f.broker->stats().analysisWindows == idle.analysisWindows &&
                      f.broker->stats().transforms == idle.transforms,
                  "fresh-data waiting is idle and does not promote a cached result on another owner frame");
            writeFrames(f, 1, true); f.broker->pump(); view.frame();
            const auto fresh = view.snapshot();
            check(fresh && fresh != picture && fresh->firstSequence + fresh->request.fftSize > watermark &&
                      fresh->firstStamp == 0 && fresh == keeper.read(),
                  "one newly written sample admits a completed hop even with a parked transport stamp");
            const auto resources = f.broker->stats();
            check(resources.consumers == 2 && resources.domains == 1 && resources.taps == 1 &&
                      resources.spectralPlans == 1,
                  "freshness actions retain one compatible domain, tap, cursor and spectral plan");
        }
    }
}

void backlogAndLifecycleFreshness() {
    Fixture f;
    Root root; root.setBounds(0, 0, 500, 340); root.setVisible(true); root.addToDesktop(0);
    auto keeper = f.broker->acquire({1});
    SharedSpectrumView view; view.setBounds(0, 0, 300, 300); root.addAndMakeVisible(view); view.present(f.broker, 1);
    writeFrames(f, 1024); f.broker->pump(); view.frame();
    check(view.snapshot() != nullptr, "backlog fixture begins with a real displayed interval");
    view.freeze(true); writeFrames(f, 4096); view.freeze(false);
    const auto backlogEnd = f.tap->written();
    for (int i = 0; i < 4; ++i) { f.broker->pump(); view.frame(); }
    check(!view.snapshot() && keeper.read() &&
              keeper.read()->firstSequence + keeper.read()->request.fftSize == backlogEnd,
          "processing a complete pre-Resume backlog cannot satisfy the sample-position barrier");
    writeFrames(f, 256); f.broker->pump(); view.frame();
    check(view.snapshot() && view.snapshot()->firstSequence + view.snapshot()->request.fftSize > backlogEnd,
          "the first completed post-Resume hop replaces the waiting picture");

    const auto reshow = [&](auto hide, auto show) {
        hide(); writeFrames(f, 256); f.broker->pump(); show(); view.frame();
        check(!view.snapshot() && keeper.read(), "reshow rejects another consumer's newer but pre-show cached interval");
        writeFrames(f, 256); f.broker->pump(); view.frame();
        check(view.snapshot() && view.snapshot() == keeper.read(), "fresh post-show audio restores the same shared publication");
    };
    reshow([&] { root.setVisible(false); }, [&] { root.setVisible(true); });
    reshow([&] { view.setTopLeftPosition(600, 0); }, [&] { view.setTopLeftPosition(0, 0); });
    reshow([&] { root.removeChildComponent(&view); }, [&] { root.addAndMakeVisible(view); });

    const auto previous = view.snapshot();
    f.tap = std::make_shared<ScopeTap>(48000, SharedAnalysis::kTapSeconds);
    writeFrames(f, 1024); f.broker->refreshSources(); view.frame();
    check(!view.snapshot() && view.status() == SharedSpectrumView::Status::Waiting,
          "tap replacement clears the old generation before its new admission");
    writeFrames(f, 1024); f.broker->pump(); view.frame();
    if (!view.snapshot()) { writeFrames(f, 256); f.broker->pump(); view.frame(); }
    check(previous && view.snapshot() && previous->generation != view.snapshot()->generation,
          "a replacement generation admits only after fresh replacement-source audio");
    auto parent = std::make_unique<juce::Component>(); parent->setBounds(0, 0, 400, 320);
    root.addAndMakeVisible(*parent); parent->addAndMakeVisible(view);
    writeFrames(f, 256); f.broker->pump(); view.frame();
    check(view.snapshot() != nullptr, "ancestor-retirement fixture begins from a current displayed picture");
    parent.reset(); writeFrames(f, 256); f.broker->pump(); root.addAndMakeVisible(view); view.frame();
    check(!view.snapshot() && keeper.read(),
          "reattachment after ancestor destruction rejects retained pre-reattachment cached data");
    writeFrames(f, 256); f.broker->pump(); view.frame();
    check(view.snapshot() && view.snapshot() == keeper.read(),
          "post-reattachment source audio restores the shared picture without a new domain");
    view.freeze(true); const auto held = view.snapshot(); f.broker->shutdown(); view.frame();
    check(held && !view.snapshot() && !view.subscribed() && view.status() == SharedSpectrumView::Status::Unavailable &&
              f.broker->stats().consumers == 0,
          "broker shutdown revokes even a lease-free Frozen publication without creating demand");
}

void detachedAnalysisWorkspace() {
    Fixture f;
    Root root; root.setBounds(0, 0, 800, 480); root.setVisible(true); root.addToDesktop(0);
    adi::ui::AnalyzerWorkspace workspace; workspace.setBounds(root.getLocalBounds()); root.addAndMakeVisible(workspace);
    workspace.primary().setSpectrumLook(adi::ui::SpectrumLook::BluPrint);
    workspace.addView();
    check(workspace.panel(1) && workspace.panel(1)->view.spectrumLook() == adi::ui::SpectrumLook::BluPrint,
          "new detached spectrum pane inherits the chosen presentation");
    auto &raw = workspace.primary();
    auto *averaged = workspace.panel(1);
    check(averaged && workspace.size() == 2, "detached workspace added a second analyzer");
    if (!averaged) return;
    averaged->setMode(SharedSpectrumView::Mode::SpectrumAverage);
    auto frame = [&] { workspace.frame(f.broker, 1, 2, "Selected"); };
    frame(); f.write(); f.broker->pump(); frame();
    check(raw.view.snapshot() && raw.view.snapshot() == averaged->view.snapshot() &&
          f.broker->stats().transforms == 1 && f.broker->stats().consumers == 2 && f.acquired == 1,
          "two visible detached analyzers share one physical tap and FFT");

    auto *viewport = raw.findParentComponentOfClass<juce::Viewport>();
    check(viewport != nullptr, "detached panes share a scrollable view");
    if (!viewport) return;
    workspace.setSize(440, 240); viewport->setViewPosition(0, 0); frame();
    check(raw.view.subscribed() && !averaged->view.subscribed() && !averaged->view.snapshot(),
          "scrolling a panel entirely offscreen releases its reader");
    viewport->setViewPosition(0, averaged->getY()); frame();
    check(!raw.view.subscribed() && averaged->view.subscribed() && !averaged->view.snapshot(),
          "scrolling to an analyzer fences the previous spectrum");
    f.write(1024); f.broker->pump(); frame();
    check(averaged->view.snapshot() != nullptr, "the revealed panel receives fresh audio");
    workspace.suspend(true);
    check(f.broker->stats().consumers == 0 && !averaged->view.snapshot(), "minimizing the detached workspace releases all demand");
    workspace.suspend(false); frame();
    check(!averaged->view.snapshot(), "restoring a minimized workspace waits for new source samples");
    f.write(2048); f.broker->pump(); frame();
    check(averaged->view.snapshot() != nullptr, "restored panel recovers on new audio");
    workspace.setBounds(root.getLocalBounds()); frame();
    workspace.removeLastView(); frame();
    check(workspace.size() == 1 && raw.view.subscribed() && f.broker->stats().consumers == 1,
          "removing a detached panel leaves the remaining analyzer subscribed");
    root.setVisible(false); check(f.broker->stats().consumers == 0, "hiding the workspace releases the last reader");
}

void compareModeProjection() {
    using adi::ui::AnalysisComparison;
    using adi::ui::AnalysisPane;
    std::array<std::shared_ptr<ScopeTap>, 3> taps{std::make_shared<ScopeTap>(48000, 2.),
        std::make_shared<ScopeTap>(48000, 2.), std::make_shared<ScopeTap>(48000, 2.)};
    auto broker = std::make_shared<SharedAnalysis>([&](adi::engine::ScopeSource s, double) {
        return taps.at(static_cast<std::size_t>(s.track - 1));
    }, [](adi::engine::ScopeSource) {}, SharedAnalysis::Mode::Manual);
    Root root; root.setBounds(0, 0, 800, 480); root.setVisible(true); root.addToDesktop(0);
    AnalysisPane pane; pane.setBounds(root.getLocalBounds()); root.addAndMakeVisible(pane);
    pane.setMode(SharedSpectrumView::Mode::Compare);
    pane.frame(broker, 1, 0); check(broker->stats().consumers == 0 && !pane.holdButton.isEnabled(),
          "compare waits for an explicit selected channel without substituting Main");
    pane.frame(broker, 1, 2, "Bass");
    const auto write = [](ScopeTap &tap, float amplitude) {
        std::array<float, 1024> data{};
        for (std::size_t i = 0; i < data.size(); ++i)
            data[i] = amplitude * static_cast<float>(std::sin(2 * std::numbers::pi * 16 * static_cast<double>(i)
                                                            / static_cast<double>(data.size())));
        tap.write(data.data(), data.data(), static_cast<std::int32_t>(data.size()), tap.written(), true);
    };
    write(*taps[0], .5f); write(*taps[1], .25f); broker->pump(); pane.frame(broker, 1, 2, "Bass");
    auto pair = pane.view.comparisonView();
    const auto delta = AnalysisComparison::difference(pair, 16);
    check(pair.status == AnalysisComparison::Status::Independent && pair.a.metadata && pair.b.metadata &&
          pair.a.metadata->endpoint.request.track == 1 && pair.b.metadata->endpoint.request.track == 2 &&
          delta.db && std::abs(*delta.db - 6.0206f) < .001f && pane.holdButton.isEnabled(),
          "compare projects identified, independently calibrated Main and selected spectra");
    pane.holdButton.onClick(); pane.frame(broker, 1, 2, "Bass");
    check(pane.view.comparisonView().referenceHeld && pane.holdButton.getButtonText() == "Resume B" &&
          broker->stats().consumers == 1, "Hold B releases one analysis consumer while Main stays live");
    const auto heldB = pane.view.comparisonView().b.binsDbfs;
    const auto beforeLook = broker->stats(); const auto firstLook = softwarePicture(pane.view);
    pane.lookBox.setSelectedId(3, juce::sendNotificationSync);
    const auto afterLook = pane.view.comparisonView();
    check(pane.lookBox.isVisible() && afterLook.referenceHeld && afterLook.b.binsDbfs.data() == heldB.data() &&
          !samePixels(firstLook, softwarePicture(pane.view)) && beforeLook.transforms == broker->stats().transforms &&
          beforeLook.consumers == broker->stats().consumers && AnalysisComparison::difference(afterLook, 16).db == delta.db,
          "changing Compare presentation preserves held B, calibrated difference and acquisition");
    pane.holdButton.onClick(); pane.frame(broker, 1, 2, "Bass");
    check(!pane.view.comparisonView().referenceHeld && !pane.view.comparisonView().b.metadata &&
          broker->stats().consumers == 2, "Resume B cannot reuse the held window as fresh data");
    write(*taps[0], .5f); write(*taps[1], .25f); broker->pump(); pane.frame(broker, 1, 2, "Bass");
    pane.holdButton.onClick();
    pane.frame(broker, 1, 3, "Vocals");
    check(!pane.view.comparisonView().referenceHeld && !pane.view.comparisonView().b.metadata,
          "selection replacement drops held B before its new name can be drawn");
    write(*taps[0], .5f); write(*taps[2], .5f); broker->pump(); pane.frame(broker, 1, 3, "Vocals");
    pane.view.freeze(true); pane.frame(broker, 1, 3, "Vocals");
    check(pane.view.comparisonView().frozen && broker->stats().consumers == 0,
          "whole comparison freeze releases both local consumers");
    pane.resetButton.onClick();
    check(!pane.view.comparisonView().frozen && !pane.view.comparisonView().a.metadata &&
          !pane.view.comparisonView().b.metadata, "compare Reset clears local holds and awaits fresh windows");
    Fixture replacement; pane.frame(replacement.broker, 1, 3, "Other project");
    check(!pane.view.comparisonView().a.metadata && !pane.view.comparisonView().b.metadata &&
          broker->stats().consumers == 0, "replacement document with repeated numeric IDs never inherits an old picture");
    root.setVisible(false);
    check(replacement.broker->stats().consumers == 0, "hidden comparison immediately releases both readers");
}

void averageModeProjection() {
    using adi::ui::AnalysisPane;
    Fixture f;
    Root root; root.setBounds(0, 0, 960, 480); root.setVisible(true); root.addToDesktop(0);
    AnalysisPane pane;
    SharedSpectrumView info, raw;
    pane.setBounds(0, 0, 480, 320); info.setBounds(480, 0, 240, 160); raw.setBounds(720, 0, 240, 160);
    root.addAndMakeVisible(pane); root.addAndMakeVisible(info); root.addAndMakeVisible(raw);
    pane.setMode(SharedSpectrumView::Mode::SpectrumAverage); info.setMode(SharedSpectrumView::Mode::SpectrumAverage);
    pane.frame(f.broker, 1, 2); info.present(f.broker, 1); raw.present(f.broker, 1);
    f.write(); f.broker->pump(); pane.view.frame(); raw.frame(); info.frame();
    const auto full = pane.view.displayedSpectrum(), boxed = info.displayedSpectrum(), plain = raw.displayedSpectrum();
    check(pane.modeBox.getSelectedId() == 7 && pane.slopeBox.isEnabled() && pane.channelBox.isEnabled() &&
          full.size() == 513 && full.data() == boxed.data() && pane.view.snapshot() == raw.snapshot() &&
          plain.data() != full.data() && f.broker->stats().transforms == 1,
          "one-second mode selects calibrated average bins and full/Info/Raw share one FFT");
    pane.lookBox.setSelectedId(2, juce::sendNotificationSync);
    check(pane.view.displayedSpectrum().data() == full.data() && pane.view.spectrumLook() == adi::ui::SpectrumLook::BluPrint &&
          pane.mode() == SharedSpectrumView::Mode::SpectrumAverage && f.broker->stats().transforms == 1,
          "average look change preserves the one-second data and shared transform");
    info.freeze(true); const auto held = info.snapshot();
    std::array<float, 1024> silence{};
    f.tap->write(silence.data(), silence.data(), 1024, 1024, true); f.broker->pump();
    pane.view.frame(); info.frame(); raw.frame();
    check(pane.view.displayedSpectrum().size() == 513 && raw.displayedSpectrum().size() == 513 &&
          pane.view.displayedSpectrum()[16] > raw.displayedSpectrum()[16] + 20.f &&
          info.snapshot() == held && info.displayedSpectrum().data() == boxed.data(),
          "silence decays the average while raw reaches the floor and frozen Info retains its own snapshot");
    info.freeze(false); info.frame();
    check(!info.snapshot() && info.displayedSpectrum().empty(), "average resume requires fresh source samples");
    f.write(2048); f.broker->pump(); pane.view.frame(); info.frame();
    check(info.snapshot() && pane.view.displayedSpectrum().data() == info.displayedSpectrum().data(),
          "resumed average reuses compatible history only after the sample fence");
    pane.view.clear(); pane.view.frame();
    check(pane.view.displayedSpectrum().empty() && !info.displayedSpectrum().empty(),
          "local reset clears both raw metadata and average projection without affecting another view");
    root.setVisible(false);
    check(!pane.view.subscribed() && !raw.subscribed() && !info.subscribed() && f.released == 1,
          "hidden average and raw panels release their single tap");
}

void classicScopeSurface() {
    using adi::ui::ClassicScopeControls;
    using adi::ui::ClassicScopePanel;
    using adi::dsp::TriggeredScope;
    ClassicScopeControls controls;
    const auto defaults = controls.settings();
    check(defaults.columns == 627 && defaults.trigger == TriggeredScope::Trigger::Free &&
          defaults.threshold == 0 && defaults.gain == 1 && defaults.holdoffSamples == 100 &&
          std::abs(defaults.columnsPerSample - std::pow(10., -2.25)) < 1.e-12 &&
          !controls.right && !controls.sync && !defaults.removeDc, "classic factory face and acquisition settings");
    ClassicScopePanel face(true);
    face.setBounds(0, 0, 825, 300);
    face.setVisible(true);
    auto picture = std::make_shared<SharedAnalysis::CaptureResult>();
    picture->sampleRate = 48000;
    picture->previous = {{.25f, .25f, 1, 1}, {.25f, .25f, 2, 2}};
    picture->current = {{.5f, .5f, 7, 7}};
    const auto pixel = [&](int x, int y) {
        juce::Image image(juce::Image::RGB, 825, 300, true, juce::SoftwareImageType{});
        { juce::Graphics graphics(image); face.paintEntireComponent(graphics, true); }
        return image.getPixelAt(38 + x, 16 + y);
    };
    const auto ink = juce::Colour(118, 118, 118);
    face.present(controls, false, picture, 0);
    check(pixel(0, 67) == ink && pixel(1, 100) == ink, "progressive picture keeps the previous valid suffix");
    controls.sync = true; face.present(controls, false, picture, 0);
    check(pixel(0, 100) == ink && pixel(0, 67) != ink, "sync redraw reads the previous sweep only");
    controls.sync = false; face.present(controls, false, picture, 7);
    check(pixel(0, 67) == ink && pixel(1, 100) != ink, "resume fence omits pre-resume columns from both sweeps");

    ClassicScopeControls edited = controls;
    bool heldFace = false;
    face.onChange = [&](const ClassicScopeControls &next) { edited = next; face.present(edited, heldFace, picture, 7); };
    face.onFreeze = [&](bool held) { heldFace = held; face.present(edited, held, picture, 7); };
    const auto clickFilm = [&](int x, int y, const char *title) {
        auto *control = face.getComponentAt(x, y);
        if (!control || control->getTitle() != title) return false;
        const auto point = control->getLocalBounds().toFloat().getCentre();
        const auto now = juce::Time::getCurrentTime();
        const juce::MouseEvent e{juce::Desktop::getInstance().getMainMouseSource(), point,
            juce::ModifierKeys::leftButtonModifier, 1.f, 0.f, 0.f, 0.f, 0.f, control, control, now, point, now, 1, false};
        control->mouseDown(e); control->mouseUp(e);
        return true;
    };
    for (auto trigger : {TriggeredScope::Trigger::Rising, TriggeredScope::Trigger::Falling,
                         TriggeredScope::Trigger::Internal, TriggeredScope::Trigger::Free}) {
        check(clickFilm(730, 100, "Trigger mode") && edited.trigger == trigger, "original trigger button cycles through four capture modes");
    }
    check(clickFilm(760, 262, "Left or right channel") && edited.right, "original channel button selects the right capture lane");
    check(clickFilm(705, 262, "DC removal") && edited.removeDc, "original DC button edits detector preprocessing");
    check(clickFilm(705, 225, "Sync redraw") && edited.sync, "original Sync Redraw button selects the completed sweep");
    check(clickFilm(767, 225, "Freeze") && heldFace && clickFilm(767, 225, "Freeze") && !heldFace, "original Freeze button toggles local demand");
    auto *timeKnob = dynamic_cast<juce::Slider *>(face.getComponentAt(713, 48));
    if (timeKnob) timeKnob->setValue(.6, juce::sendNotificationSync);
    check(timeKnob && std::abs(edited.time - .6f) < 1.e-6f, "original Time knob updates the acquisition request");

    Fixture f;
    Root root; root.setBounds(0, 0, 1000, 600); root.setVisible(true); root.addToDesktop(0);
    adi::ui::AnalysisPane pane;
    SharedSpectrumView info;
    pane.setBounds(0, 0, 850, 400); info.setBounds(0, 400, 220, 160);
    root.addAndMakeVisible(pane); root.addAndMakeVisible(info);
    pane.setMode(SharedSpectrumView::Mode::ClassicScope); info.setMode(SharedSpectrumView::Mode::ClassicScope);
    pane.frame(f.broker, 1, 2); info.present(f.broker, 1); info.frame();
    check(pane.modeBox.getSelectedId() == 6 && !pane.channelBox.isVisible() && !pane.freezeButton.isVisible() &&
          pane.expandButton.isVisible(), "classic exposes its native channel and freeze controls");
    f.write(); f.broker->pump(); pane.view.frame(); info.frame();
    const auto first = pane.view.captureSnapshot();
    check(first && first == info.captureSnapshot() && !first->current.empty() &&
          f.broker->stats().transforms == 0 && f.acquired == 1, "classic full and Info share one capture and do no FFT");
    controls.sync = true; pane.view.setClassicControls(controls);
    check(pane.view.captureSnapshot() == first && f.acquired == 1, "sync redraw does not restart a scope cursor");
    info.freeze(true); f.write(1024); f.broker->pump(); pane.view.frame(); info.frame();
    check(first && info.captureSnapshot() == first && pane.view.captureSnapshot() != first &&
          !info.subscribed(), "local freeze retains its trace while another view progresses");
    info.freeze(false); info.frame();
    check(!info.captureSnapshot(), "resume on a shared source waits for columns after its sample fence");
    f.write(2048); f.broker->pump(); info.frame();
    check(info.captureSnapshot() && info.captureSnapshot()->current.back().firstSequence >= 2048,
          "resume accepts a complete new acquisition column");
    controls.trigger = TriggeredScope::Trigger::Rising; controls.right = true; controls.removeDc = true;
    pane.view.setClassicControls(controls); pane.view.frame();
    check(!pane.view.captureSnapshot() && info.captureSnapshot(), "changed lane and trigger start a new scope profile only");
    pane.setMode(SharedSpectrumView::Mode::Scope);
    check(pane.modeBox.getSelectedId() == 2 && pane.freezeButton.isVisible() &&
          !pane.view.captureSnapshot() && info.subscribed(), "legacy Scope remains available independently");
    root.setVisible(false);
    check(!info.subscribed() && !pane.view.subscribed() && f.released == 1, "hide releases all analysis demand");
}

void stereoBallisticsSurface() {
    using Mode = SharedSpectrumView::Mode;
    Fixture f;
    Root root; root.setBounds(0, 0, 900, 600); root.setVisible(true); root.addToDesktop(0);
    adi::ui::AnalysisPane pane;
    SharedSpectrumView info;
    pane.setBounds(0, 0, 800, 395); info.setBounds(0, 420, 190, 115);
    root.addAndMakeVisible(pane); root.addAndMakeVisible(info);
    pane.setMode(Mode::StereoEnvelope); info.setMode(Mode::StereoEnvelope);
    pane.frame(f.broker, 1, 2); info.present(f.broker, 1); info.frame();
    check(pane.modeBox.getSelectedId() == 9 && !pane.channelBox.isEnabled() && pane.freezeButton.isVisible() &&
          info.status() == SharedSpectrumView::Status::Waiting, "stereo ballistics is a visible optional two-channel meter");
    const auto emptyPicture = softwarePicture(info);
    f.write(); f.broker->pump(); pane.view.frame(); info.frame();
    const auto initial = info.captureSnapshot();
    check(initial && initial->stereoEnvelope && initial == pane.view.captureSnapshot() &&
          initial->stereoEnvelope->peak[0] > .45 && initial->stereoEnvelope->signCoincidence > 0 &&
          f.broker->stats().domains == 1 && f.broker->stats().transforms == 0 && f.acquired == 1 &&
          !samePixels(emptyPicture, softwarePicture(info)), "visible compact meter draws real stereo data from one shared non-FFT source");
    adi::ui::ClassicScopeControls controls; controls.removeDc = true;
    info.setChannel(SharedAnalysis::Channel::Side); info.setClassicControls(controls);
    check(info.captureSnapshot() == initial, "changing spectral lane or dormant scope settings preserves stereo metering state");
    info.freeze(true);
    f.write(1024); f.broker->pump(); pane.view.frame(); info.frame();
    check(info.captureSnapshot() == initial && !info.subscribed() && pane.view.captureSnapshot() != initial,
          "freezing the compact meter releases its reader while the full meter advances");
    info.freeze(false); info.frame();
    check(!info.captureSnapshot(), "resumed meter waits for a publication past its own sample boundary");
    writeFrames(f, 7); f.broker->pump(); info.frame();
    check(info.captureSnapshot() && info.captureSnapshot()->endSequence == 2055, "new stereo samples wake a resumed compact view");
    pane.view.clear(); pane.view.frame();
    check(!pane.view.captureSnapshot() && info.captureSnapshot(), "clearing one meter does not clear a sibling meter");
    root.setVisible(false);
    check(!info.subscribed() && !pane.view.subscribed() && f.broker->stats().domains == 0 && f.released == 1,
          "last invisible stereo meter releases all analysis work");
}

void permanentMeter() {
    using namespace adi::ui;
    Fixture f; Root root; root.setBounds(0,0,256,550); root.setVisible(true); root.addToDesktop(0);
    MixOutputMeter meter; meter.setBounds(root.getLocalBounds()); root.addAndMakeVisible(meter);
    SharedSpectrumView sibling; sibling.setBounds(0,0,80,168); root.addAndMakeVisible(sibling); sibling.setMode(SharedSpectrumView::Mode::StereoEnvelope);
    auto loudness=std::make_shared<MainMeterSource>(); loudness->track=1; int reads=0;
    loudness->read=[&]() -> std::optional<MainMeterSnapshot> { ++reads; return MainMeterSnapshot{1,48000,3,-12,-13,-14,-1}; };
    sibling.present(f.broker,1); meter.frame(f.broker,1,loudness);
    check(f.acquired==1 && f.broker->stats().domains==1 && reads==0,"rail and passive stereo view share one ordered capture");
    f.write(4096); f.broker->pump(); meter.frame(f.broker,1,loudness); sibling.frame();
    check(meter.display.captureSnapshot() && meter.display.captureSnapshot()==sibling.captureSnapshot() && reads==1 &&
          f.broker->stats().transforms==0,"permanent meter reads real stereo values and matched Main metering without an FFT");
    meter.frame(f.broker,1,loudness);
    check(reads==1, "idle meter repaints and service queries stop until the publication or service changes");
    if (const auto captured=meter.display.captureSnapshot(); captured && captured->stereoEnvelope) {
        const auto beforeStyle = f.broker->stats();
        const auto oldBounds = meter.scaleBox.getBounds();
        const auto previous = look::appearance();
        look::apply(ThemeId::Light, DensityId::Open);
        meter.setAppearance(look::appearance());
        const auto light = softwarePicture(meter.display);
        meter.frame(f.broker,1,loudness);
        check(light.getPixelAt(0,0).getARGB() == themeFor(ThemeId::Light).frame &&
              meter.scaleBox.getHeight() > oldBounds.getHeight() && meter.display.captureSnapshot() == captured &&
              sibling.captureSnapshot() == captured && f.acquired == 1 && reads == 1 &&
              beforeStyle.consumers == f.broker->stats().consumers && beforeStyle.cursorReads == f.broker->stats().cursorReads &&
              beforeStyle.transforms == f.broker->stats().transforms,
              "meter appearance changes drawing and geometry while retaining its subscription, readings and analysis work");
        look::apply(previous.theme, previous.density);
        meter.setAppearance(previous);
        const auto image=softwarePicture(meter.display);
        meter.floatButton.setToggleState(false,juce::sendNotificationSync);
        check(!samePixels(image,softwarePicture(meter.display)) && meter.display.captureSnapshot()==captured,
              "Float changes the dynamic bar anchor without touching audio or refreshing capture");
        meter.scaleBox.setSelectedId(3,juce::sendNotificationSync);
        check(!samePixels(image,softwarePicture(meter.display)) && meter.display.captureSnapshot()==captured,
              "reference scale is a display projection");
    }
    f.write(256); // buffered before reset: these samples must not enter the next interval
    meter.resetButton.onClick(); sibling.frame(); f.broker->pump(); meter.frame(f.broker,1,loudness);
    check(!meter.display.captureSnapshot() && !sibling.captureSnapshot(),"reset discards pre-click backlog and clears all readers of this meter interval");
    f.write(256); f.broker->pump(); meter.frame(f.broker,1,loudness);
    check(meter.display.captureSnapshot()!=nullptr,"new samples restart the meter interval");
    meter.channelBox.setSelectedId(2,juce::sendNotificationSync);
    check(f.broker->stats().domains==2 && f.acquired==1 && !meter.display.captureSnapshot(),
          "M/S and L/R use separate histories on the same physical tap");
    f.write(4096); f.broker->pump(); meter.frame(f.broker,1,loudness);
    check(meter.display.captureSnapshot()!=nullptr,"channel layout change starts a new real capture");
    meter.channelBox.setSelectedId(1,juce::sendNotificationSync);
    using Envelope = adi::dsp::StereoEnvelopeMeter;
    const std::array weightChoices{Envelope::Weighting::A, Envelope::Weighting::C, Envelope::Weighting::K};
    std::array<float, 480> samples{};
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = .5f * static_cast<float>(std::sin(2. * std::numbers::pi * static_cast<double>(i) / 480.));
    std::int64_t stamp = 5120;
    for (std::size_t i = 0; i < weightChoices.size(); ++i) {
        meter.scaleBox.setSelectedId(5 + static_cast<int>(i),juce::sendNotificationSync);
        check(!meter.display.captureSnapshot() && f.broker->stats().domains == 2 && f.acquired == 1,
              "choosing weighting starts a new profile without replacing the physical tap or the sibling stream");
        f.tap->write(samples.data(), samples.data(), static_cast<int>(samples.size()), stamp, true);
        stamp += static_cast<std::int64_t>(samples.size());
        f.broker->pump(); meter.frame(f.broker,1,loudness); sibling.frame();
        Envelope direct;
        const auto prepared = direct.prepare({48000., .6, .5, .5, 1.e-6, false, weightChoices[i]});
        const auto valid = direct.process(samples, samples);
        const auto weighted = meter.display.captureSnapshot();
        check(prepared && valid && weighted && weighted->stereoEnvelope == direct.reading() &&
                  weighted != sibling.captureSnapshot(), "scale menu selects the intended passive weighting profile");
    }
    meter.setVisible(false);
    meter.scaleBox.setSelectedId(5,juce::sendNotificationSync);
    check(!meter.display.subscribed() && f.broker->stats().domains == 1,
          "changing weighting while hidden starts no analysis work");
    meter.setVisible(true);
    using Audition = adi::engine::MainAudition;
    Audition listening = Audition::Stereo;
    meter.setAuditionSink([&](Audition value) { listening = value; });
    const auto work = f.broker->stats();
    meter.listenBox.setSelectedId(5, juce::sendNotificationSync);
    check(listening == Audition::Side && f.broker->stats().transforms == work.transforms &&
          f.broker->stats().cursorReads == work.cursorReads, "audition uses the monitor output and adds no analysis work");
    meter.suspend(true);
    check(listening == Audition::Stereo && meter.listenBox.getSelectedId() == 1, "leaving Mix returns Main monitoring to stereo");
    meter.suspend(false);
    meter.listenBox.setSelectedId(2, juce::sendNotificationSync);
    meter.setAuditionSink({});
    check(listening == Audition::Stereo && !meter.listenBox.isEnabled(), "detaching the monitor restores its old output");
    root.setVisible(false); const auto before=reads;
    meter.frame(f.broker,1,loudness);
    check(f.broker->stats().consumers==0 && f.released==1 && reads==before,"hidden meter windows retire all analysis and service reads");
}

void mixAnalyserPages() {
    using Pages = adi::ui::MixAnalysers;
    auto snapshot = std::make_shared<adi::engine::Snapshot>(); snapshot->seq = 1;
    for (const auto &n : {std::pair{1, "Main"}, std::pair{2, "Vocal"}, std::pair{3, "Bass"}}) {
        auto track = std::make_shared<adi::engine::TrackNode>(); track->id = n.first; track->name = n.second; track->kind = n.first == 1 ? "master" : "audio";
        snapshot->tracks.push_back(track);
    }
    adi::ui::SnapshotReader reader(snapshot);
    Root root; root.setBounds(0, 0, 1100, 650); root.setVisible(true); root.addToDesktop(0);
    Fixture f;
    Pages pages; pages.setBounds(root.getLocalBounds()); root.addAndMakeVisible(pages);
    pages.frame(f.broker, reader, 1, 2);
    check(pages.page() == Pages::Page::All && pages.sourceBox.getNumItems() == 4 && pages.target(1,2) == 1 &&
          f.broker->stats().consumers >= 5, "All shows complementary measurements on Main and the real track list");
    f.write(); f.broker->pump(); pages.frame(f.broker, reader, 1, 2);
    check(f.broker->stats().transforms == 1, "All shares the spectrum transform with its spectrogram");
    pages.setPage(Pages::Page::Spectrum); pages.frame(f.broker, reader, 1, 2);
    check(f.broker->stats().consumers == 1 && pages.detail.view.track() == 1 &&
          pages.detail.modeBox.isItemEnabled(7), "single Spectrum retains the one-second option and releases other tiles");
    const auto previous = adi::ui::look::appearance();
    const auto compactControl = pages.pageBox.getHeight();
    const auto beforeLayout = f.broker->stats();
    adi::ui::look::apply(adi::ui::ThemeId::Light, adi::ui::DensityId::Open);
    pages.setAppearance(adi::ui::look::appearance());
    pages.frame(f.broker, reader, 1, 2);
    check(pages.pageBox.getHeight() > compactControl && pages.detail.view.track() == 1 &&
              f.broker->stats().consumers == beforeLayout.consumers &&
              f.broker->stats().transforms == beforeLayout.transforms,
          "open-density analyser controls relayout without replacing their measurements");
    adi::ui::look::apply(previous.theme, previous.density);
    pages.setAppearance(previous);
    pages.sourceBox.setSelectedId(2, juce::sendNotificationSync); pages.frame(f.broker, reader, 1, 3);
    check(pages.detail.view.track() == 3, "Follow selection follows the current stable track ID");
    pages.sourceBox.setSelectedId(4, juce::sendNotificationSync); pages.frame(f.broker, reader, 1, 3);
    check(pages.detail.view.track() == 2, "named Vocal source stays independent of selection");
    auto removed = std::make_shared<adi::engine::Snapshot>(); removed->seq = 2; removed->tracks = {snapshot->tracks.front(), snapshot->tracks.back()};
    adi::ui::SnapshotReader changed(removed);
    pages.frame(f.broker, changed, 1, 3);
    check(pages.sourceBox.getText() == "Channel unavailable" && pages.detail.view.track() == 0 &&
          !pages.detail.view.subscribed(), "removing a named source does not redirect its display to another channel");
    pages.setPage(Pages::Page::Analysis); pages.frame(f.broker, changed, 1, 3);
    check(!pages.sourceBox.isVisible() && f.broker->stats().spectralPlans == 0,
          "channel table uses time-domain measurements from its own visible rows");
    pages.suspend(true); root.setVisible(false);
    check(f.broker->stats().consumers == 0, "hiding or suspending the workspace releases every analyser");
}

void spectrumLooks() {
    using namespace adi::ui;
    const auto green = spectrumAxis(SpectrumLook::Span), blue = spectrumAxis(SpectrumLook::BluPrint),
               live = spectrumAxis(SpectrumLook::Live);
    check(green.lowHz == 20 && green.highHz == 20000 && green.positionForDb(-18) == 0 &&
          green.positionForDb(-48) == .5f && green.divisionDb == 6, "green spectrum uses the 60 dB working range");
    check(blue.lowHz == 10 && blue.highHz == 30000 && blue.positionForDb(-50) == .5f && blue.divisionDb == 10,
          "blue spectrum uses 10 dB divisions and extends to 30 kHz");
    check(live.lowHz == 10 && live.highHz == 24000 && live.positionForDb(-60) == .5f && live.divisionDb == 12,
          "compact line spectrum uses a 120 dB range");
    for (auto axis : {green, blue, live}) {
        check(std::abs(axis.hzAt(axis.positionForHz(1000))-1000.) < 1e-9 &&
              std::abs(axis.positionForHz(1000)-axis.positionForHz(100) -
                       (axis.positionForHz(100)-axis.positionForHz(10))) < 1e-12,
              "spectrum cursor and decade marks use one logarithmic coordinate");
    }
    SpectrumPlot chart; chart.setLook(SpectrumLook::BluPrint);
    juce::Image pixels(juce::Image::RGB, 800, 200, true, juce::SoftwareImageType());
    juce::Rectangle<int> graph;
    { juce::Graphics g(pixels); graph = chart.grid(g, pixels.getBounds()); }
    const auto empty = pixels.createCopy();
    const std::array<float, 17> steady{-30,-30,-30,-30,-30,-30,-30,-30,-30,-30,-30,-30,-30,-30,-30,-30,-30};
    { juce::Graphics g(pixels); chart.trace(g, graph, 16000, 32, steady, {}, chart.primaryColour(), true); }
    const auto x = [&](double hz) { return graph.getX() + juce::roundToInt(blue.positionForHz(hz) * (graph.getWidth()-1)); };
    check(pixels.getPixelAt(x(6000), graph.getCentreY()) != empty.getPixelAt(x(6000), graph.getCentreY()) &&
          pixels.getPixelAt(x(10000), graph.getCentreY()) == empty.getPixelAt(x(10000), graph.getCentreY()),
          "blue fill reaches real bins and leaves space above source Nyquist empty");
    Fixture f;
    Root root; root.setBounds(0, 0, 450, 300); root.setVisible(true); root.addToDesktop(0);
    AnalysisPane pane; pane.setBounds(root.getLocalBounds()); root.addAndMakeVisible(pane);
    pane.frame(f.broker, 1, 0); f.write(); f.broker->pump(); pane.frame(f.broker, 1, 0);
    pane.view.freeze(true); const auto raw = pane.view.snapshot();
    const auto stats = f.broker->stats();
    const auto original = softwarePicture(pane.view);
    pane.lookBox.setSelectedId(2, juce::sendNotificationSync); const auto blueImage = softwarePicture(pane.view);
    pane.lookBox.setSelectedId(3, juce::sendNotificationSync); const auto liveImage = softwarePicture(pane.view);
    pane.lookBox.setSelectedId(1, juce::sendNotificationSync);
    const auto after = f.broker->stats();
    check(raw && pane.view.snapshot() == raw && pane.view.frozen() && raw->binsDbfs.data() == pane.view.displayedSpectrum().data() &&
          !samePixels(original, blueImage) && !samePixels(blueImage, liveImage) && !samePixels(liveImage, original) &&
          samePixels(original, softwarePicture(pane.view)), "all three distinct spectrum projections redraw the same frozen bins");
    check(stats.cursorReads == after.cursorReads && stats.transforms == after.transforms && stats.publications == after.publications &&
          stats.consumers == after.consumers, "changing looks only redraws the existing publication");
    pane.setMode(SharedSpectrumView::Mode::Phase);
    check(!pane.lookBox.isVisible(), "spectrum looks are only offered for frequency plots");
}

void spectrumSlopeProjection() {
    using namespace adi::ui;
    constexpr std::array<std::array<double, 2>, 5> points{{{250., -9.}, {500., -4.5}, {1000., 0.}, {2000., 4.5}, {4000., 9.}}};
    for (const auto &point : points)
        check(spectrumDisplayOffset(SpectrumSlope::Tilt45, point[0]) == point[1] &&
                  spectrumDisplayOffset(SpectrumSlope::Flat, point[0]) == 0,
              "display slope has the explicit octave/pivot law while Flat remains exact zero");
    check(spectrumDisplayOffset(SpectrumSlope::Tilt45, 1000.) == 0 &&
              spectrumDisplayOffset(SpectrumSlope::Tilt45, 0.) == 0 &&
              spectrumDisplayOffset(SpectrumSlope::Tilt45, -1.) == 0 &&
              spectrumDisplayOffset(SpectrumSlope::Tilt45, std::numeric_limits<double>::infinity()) == 0 &&
              spectrumDisplayOffset(SpectrumSlope::Tilt45, std::numeric_limits<double>::quiet_NaN()) == 0,
          "pivot is exact and DC/nonpositive/nonfinite frequencies never enter a logarithm");
    SpectrumSlopeCache cache;
    check(!cache.prepare(SpectrumSlope::Flat, 48000, 1024, 513) && cache.offsets().empty(),
          "the default Flat projection allocates no offset storage");
    check(cache.prepare(SpectrumSlope::Tilt45, 64000, 1024, 513) && cache.offsets().size() == 513 &&
              cache.offsets()[0] == 0 && cache.offsets()[16] == 0,
          "prepared slope uses actual Fs/N bin frequencies including unmodified DC and exact pivot");
    const auto *storage = cache.offsets().data();
    check(!cache.prepare(SpectrumSlope::Tilt45, 64000, 1024, 513) && cache.offsets().data() == storage,
          "unchanged projection setup returns before allocation or logarithm recomputation");
    const auto old = cache.offsets()[32];
    check(cache.prepare(SpectrumSlope::Tilt45, 128000, 1024, 513) && cache.offsets()[32] == old + 4.5f,
          "rate replacement updates the display-frequency offsets");
    check(cache.prepare(SpectrumSlope::Tilt45, 128000, 2048, 1025) && cache.offsets()[32] == old,
          "FFT-size replacement restores the corresponding calibrated bin frequencies");
    check(cache.prepare(SpectrumSlope::Tilt45, 48000, 65536, 32769) && cache.offsets().size() == 32769 &&
              cache.prepare(SpectrumSlope::Tilt45, 48000, 65568, 32785) && cache.offsets().empty(),
          "projection cache obeys the existing maximum FFT bound and rejects oversized metadata");
    check(spectrumSlopeFromId("unknown") == SpectrumSlope::Flat && !validSpectrumSlopeId("unknown") &&
              spectrumSlopeId(SpectrumSlope::Tilt45) == "tilt45",
          "stable slope IDs validate persistence and fall back honestly for unknown input");

    Fixture f;
    Root root; root.setBounds(0, 0, 660, 340); root.setVisible(true); root.addToDesktop(0);
    SharedSpectrumView full, info;
    full.setBounds(0, 0, 300, 300); info.setBounds(330, 0, 300, 300);
    root.addAndMakeVisible(full); root.addAndMakeVisible(info); full.present(f.broker, 1); info.present(f.broker, 1);
    writeFrames(f, 1024); f.broker->pump(); full.frame(); info.frame();
    const auto original = softwarePicture(full), compact = softwarePicture(info);
    const auto snapshot = full.snapshot();
    check(snapshot && snapshot == info.snapshot() && samePixels(original, compact),
          "slope fixture begins with exact shared calibrated data and identical Flat pictures");
    const auto raw = snapshot ? snapshot->binsDbfs : std::vector<float>{};
    full.freeze(true); const auto frozenFlat = softwarePicture(full); const auto before = f.broker->stats();
    full.setSpectrumSlope(SpectrumSlope::Tilt45); const auto tilted = softwarePicture(full);
    check(snapshot && !samePixels(frozenFlat, tilted) && full.snapshot() == snapshot && full.frozen() &&
              snapshot->binsDbfs == raw && samePixels(compact, softwarePicture(info)),
          "Frozen Spectrum reprojects locally without mutating its retained bins or another consumer");
    for (int i = 0; i < 4; ++i) { full.frame(); (void)softwarePicture(full); }
    const auto after = f.broker->stats();
    check(after.transforms == before.transforms && after.analysisWindows == before.analysisWindows &&
              after.publications == before.publications && after.cursorReads == before.cursorReads &&
              after.consumers == before.consumers && after.domains == before.domains && after.taps == before.taps,
          "slope changes and unchanged Frozen frames create no measurement, transform or demand work");
    full.setSpectrumSlope(SpectrumSlope::Flat);
    check(samePixels(frozenFlat, softwarePicture(full)) && full.snapshot() == snapshot && snapshot->binsDbfs == raw,
          "returning Flat restores the exact original pixels and raw measurement");
    full.setSpectrumSlope(SpectrumSlope::Tilt45); full.freeze(false); writeFrames(f, 256); f.broker->pump(); full.frame(); info.frame();
    check(full.snapshot() && full.snapshot() == info.snapshot() && f.broker->stats().domains == 1 &&
              f.broker->stats().taps == 1 && f.broker->stats().spectralPlans == 1,
          "differing live display slopes still share one compatible result, source and FFT");
    full.setMode(SharedSpectrumView::Mode::Meters); f.broker->pump(); full.frame();
    check(full.snapshot() && full.snapshot()->outputs & SharedAnalysis::Meters,
          "meter-isolation oracle uses a real shared meter publication");
    const auto meterFlat = softwarePicture(full); full.setSpectrumSlope(SpectrumSlope::Flat);
    check(samePixels(meterFlat, softwarePicture(full)), "Spectrum slope never modifies raw sample peak/RMS presentation");
    check(SharedSpectrumViewTestAccess::offsetCount(full) == 0,
          "choosing Flat releases prior offsets immediately even outside Spectrum mode");
    full.setMode(SharedSpectrumView::Mode::Spectrum); f.broker->pump(); full.frame(); full.setSpectrumSlope(SpectrumSlope::Tilt45);
    check(SharedSpectrumViewTestAccess::offsetCount(full) == 513, "visible tilted Spectrum owns a prepared bounded projection");
    full.setVisible(false); full.setSpectrumSlope(SpectrumSlope::Flat);
    check(SharedSpectrumViewTestAccess::offsetCount(full) == 0,
          "choosing Flat while hidden releases the prepared projection without a future frame");

    AnalysisPane pane; pane.setSpectrumSlope(SpectrumSlope::Tilt45);
    for (const auto mode : {SharedSpectrumView::Mode::Spectrum, SharedSpectrumView::Mode::Scope,
                           SharedSpectrumView::Mode::Meters, SharedSpectrumView::Mode::Phase, SharedSpectrumView::Mode::Spectrogram}) {
        pane.setMode(mode);
        check(pane.slopeBox.isEnabled() == (mode == SharedSpectrumView::Mode::Spectrum) &&
                  pane.view.spectrumSlope() == SpectrumSlope::Tilt45 && pane.requestedSpectrumSlope() == SpectrumSlope::Tilt45,
              "slope control is Spectrum-only while retaining its local preference across other modes");
    }
}

} // namespace
int main() {
    juce::ScopedJuceInitialiser_GUI initialiser;
    try { sharingAndVisibility(); sourceAndOwnerLifetime(); parentDestruction(); modesSourcesAndFreeze(); pendingSourceLease(); cappedFrozenHistoryAndIdleReset();
          mainReadoutFormatProjection(); mainMetersSharedPresentation(); compactAnalyzerDock(); palettesAndFrozenRaster(); restartedRasterDomain();
          freshActionsWithSharedConsumer(); backlogAndLifecycleFreshness(); spectrumSlopeProjection(); spectrumLooks(); classicScopeSurface(); averageModeProjection();
          compareModeProjection(); detachedAnalysisWorkspace(); stereoBallisticsSurface(); mixAnalyserPages(); permanentMeter(); }
    catch (const std::exception &e) { ++failures; std::printf("FAIL exception: %s\n", e.what()); }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
