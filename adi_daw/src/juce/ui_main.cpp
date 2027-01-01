// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/appdata.hpp"
#include "adi/plugin_registry.hpp"
#include "adi/engine/clip_details.hpp"
#include "adi/engine/recording_recovery_plan.hpp"
#include "adi/engine/sample_preview.hpp"
#include "adi/history.hpp"
#include "adi/interchange/midi_clip_file.hpp"
#include "adi/ui/midi_tracks.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/recording_commands.hpp"
#include "adi/render/queue.hpp"
#include "adi/render/host_dispatch.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/settings/device_grant.hpp"
#include "adi/ui/audio_test_tone.hpp"
#include "adi/ui/audio_drop.hpp"
#include "adi/ui/export_preferences.hpp"
#include "adi/ui/export_interruption.hpp"
#include "adi/ui/export_destination.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/ui/library_folder_settings.hpp"
#include "adi/ui/starter_drums.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include "adi/ui/plugin_hold_off.hpp"
#include "adi/ui/plugin_scan.hpp"
#include "adi/ui/plugin_state_quit.hpp"
#include "adi/project_backup.hpp"
#include "adi/ui/project_backup_schedule.hpp"
#include "adi/ui/project_document.hpp"
#include "adi/ui/progress_labels.hpp"
#include "adi/ui/project_library.hpp"
#include "adi/ui/recording_edits.hpp"
#include "adi/ui/save_as_target.hpp"
#include "juce/device_bridge.hpp"
#include "juce/editor_host_component.hpp"
#include "juce/juce_device_loader.hpp"
#include "juce/plugin_search_settings.hpp"
#include "app_audio_page.hpp"
#include "juce/net_plugin_server.hpp"
#include "app_control.hpp"
#include "app_midi_ports.hpp"
#include "adi/engine/midi_input_route.hpp"
#include "ui_backup_trash.hpp"
#include "ui_diagnostic_log.hpp"
#include "ui_export.hpp"
#include "ui_export_advanced.hpp"
#include "adi/ui/export_presets.hpp"
#include "ui_floating.hpp"
#include "ui_project_media.hpp"
#include "ui_settings.hpp"
#include "ui_shell.hpp"
#include "adi/edit_plan.hpp"
#include "window_release.hpp"
#include "mix_function_host.hpp"
#include "adi_app_resources.hpp"
#include <algorithm>
#include <chrono>
#include <optional>
#include <juce_audio_utils/juce_audio_utils.h>
#include <atomic>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <semaphore>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <stop_token>
#include <system_error>
#include <thread>
#include <future>
namespace adi::ui {
namespace {
std::string withWarning(std::string message, const std::string &warning) {
    if (!warning.empty()) {
        if (!message.empty())
            message += ' ';
        message += warning;
    }
    return message;
}

std::string renderStage(const render::HeavyJobStatus &status) {
    using Phase = render::HeavyJobPhase;
    if (status.cancelling)
        return "Cancelling…";
    switch (status.phase) {
    case Phase::preparing: return "Preparing…";
    case Phase::loadingDevices: {
        auto text = "Loading devices " + std::to_string(status.completedDevices) + " of " +
                    std::to_string(status.totalDevices);
        if (!status.device.empty())
            text += " · " + status.device;
        return text;
    }
    case Phase::buildingGraph: return "Building the render graph…";
    case Phase::rendering:
        return status.fraction < 0.0 ? "Rendering…" :
               "Rendering " + std::to_string(static_cast<int>(std::clamp(status.fraction, 0.0, 1.0) * 100)) + "%";
    case Phase::finalizing: return "Finishing…";
    }
    return {};
}

// The document's process with the keyboard in front of it (N60's window half): in the device callback
// the feed drains the MIDI ports' rings into the session's live input, stamped in this block's stream
// samples, and then the document renders the block. A device (re)start re-anchors the feed and resets
// the session's input, as `Session::enqueueMidiInput` asks of a producer whose sample clock restarts.
class LiveMidiProcessor final : public engine::BlockProcessor {
  public:
    LiveMidiProcessor(ProjectDocument *document, MidiInputFeed &feed, engine::SamplePreview &preview,
                      float standalonePreviewGain, MidiOutputFeed *output)
        : document_(document), feed_(feed), preview_(preview), standalonePreviewGain_(standalonePreviewGain),
          output_(output) {}
    void prepare(double sampleRate, std::int32_t maxFrames) override {
        rate_ = sampleRate;
        resetCpuLoad();
        feed_.restart();
        if (output_)
            output_->reset();
        if (document_) {
            document_->session().resetMidiInput();
            document_->prepare(sampleRate, maxFrames);
            document_->session().graph().setTrackTimingEnabled(true);
        }
    }
    void process(const engine::AudioIo &io) noexcept override {
        const auto started = juce::Time::getMillisecondCounterHiRes();
        engine::BlockWork work;
        if (document_) {
            auto &session = document_->session();
            feed_.pump(io.streamTimeSamples, io.frames, rate_, started,
                       [&session](std::int64_t sample, const engine::Event &event, std::int64_t inputSample,
                                  std::uint64_t port, std::int64_t lateFrames) noexcept {
                           return session.enqueueMidiInput(sample, event, inputSample, port, lateFrames);
                       }, [&session]() noexcept { session.resetMidiInput(); });
            if (output_) {
                MidiOutputFeed::Block output(*output_, io.streamTimeSamples, started, rate_);
                auto rendered = io;
                rendered.midiHardware = &output.sink;
                document_->process(rendered);
            } else {
                document_->process(io);
            }
        } else {
            for (int channel = 0; io.out && channel < io.numOut; ++channel)
                if (auto *samples = io.out[channel])
                    std::fill_n(samples, io.frames, 0.f);
            preview_.mix(io, rate_, 0, standalonePreviewGain_);
        }
        testTone.mix(io, rate_);
        // JUCE's manager smooths its reading and clamps it to 100%. Measure the actual work
        // against this callback's frame count so Current and Average can show overloads.
        if (io.frames <= 0 || !(rate_ > 0.))
            return;
        const auto elapsedMs = juce::Time::getMillisecondCounterHiRes() - started;
        const auto load = static_cast<float>(elapsedMs * rate_ / (1000. * io.frames));
        const float previous = averageCpuLoad_.load(std::memory_order_relaxed);
        constexpr float smoothing = .2f;
        averageCpuLoad_.store(previous < 0.f ? load : previous + smoothing * (load - previous),
                              std::memory_order_relaxed);
        currentCpuLoad_.store(load, std::memory_order_release);
        if (lateBlocks_.record(io, static_cast<std::uint64_t>(elapsedMs * 1.e6),
                               static_cast<std::uint64_t>(io.frames * 1.e9 / rate_), work))
            cpuEvents_.fetch_or(kMissedDeadline | (work.disk ? kDiskUnderrun : 0u), std::memory_order_release);
    }
    void processDropout(std::int64_t streamStart, std::int32_t frames) noexcept override {
        if (document_)
            document_->processDropout(streamStart, frames);
        lateBlocks_.dropout(streamStart, frames);
        cpuEvents_.fetch_or(kMissedDeadline, std::memory_order_release);
    }
    void release() override {
        resetCpuLoad();
        if (output_)
            output_->reset();
        if (document_)
            document_->release();
    }
    // Message-thread reader, newest first. The reference lasts until the next read.
    const engine::LateBlocks::History &lateBlocks() noexcept { return lateBlocks_.read(); }
    std::optional<TransportBar::CpuLoad> cpuLoad() noexcept {
        const auto events = cpuEvents_.exchange(0, std::memory_order_acquire);
        const auto current = currentCpuLoad_.load(std::memory_order_acquire);
        const bool missed = (events & kMissedDeadline) != 0;
        const auto &history = lateBlocks();
        if (current < 0.f && !missed && !history.size)
            return {};
        TransportBar::CpuLoad load{current, averageCpuLoad_.load(std::memory_order_relaxed),
                                   missed, (events & kDeviceReset) != 0};
        // A later miss can replace the disk event at the head of the history between ticks.
        load.diskUnderrun = (events & kDiskUnderrun) != 0;
        if (history.size) load.late = history.blocks[0];
        return load;
    }
    AudioTestTone testTone;

  private:
    engine::LateBlocks lateBlocks_;
    void resetCpuLoad() noexcept {
        lateBlocks_.reset();
        currentCpuLoad_.store(-1.f, std::memory_order_release);
        averageCpuLoad_.store(-1.f, std::memory_order_relaxed);
        cpuEvents_.store(kDeviceReset, std::memory_order_release);
    }
    ProjectDocument *document_;
    MidiInputFeed &feed_;
    engine::SamplePreview &preview_;
    const float standalonePreviewGain_;
    MidiOutputFeed *output_;
    double rate_ = 0;
    static_assert(std::atomic<float>::is_always_lock_free && std::atomic<unsigned>::is_always_lock_free);
    std::atomic<float> currentCpuLoad_{-1.f}, averageCpuLoad_{-1.f};
    // Latch short overruns for the timer; a device restart discards the previous stream's events.
    static constexpr unsigned kMissedDeadline = 1, kDeviceReset = 2, kDiskUnderrun = 4;
    std::atomic<unsigned> cpuEvents_{0};
};
// A name typed into a save chooser, as an `.adi` file. Appended, never swapped in: JUCE's
// `withFileExtension` cuts the name at its last dot, so "Song v1.2" would become "Song v1.adi"
// where Live writes "Song v1.2.als". The native choosers on Windows and macOS add the extension
// themselves; Linux's hand the typed name back.
juce::File withExtension(const juce::File &file, const char *extension) {
    if (file.hasFileExtension(extension))
        return file;
    return file.getParentDirectory().getChildFile(file.getFileName() + "." + extension);
}
juce::File withAdiExtension(const juce::File &file) { return withExtension(file, "adi"); }
juce::File fileFromPath(const std::filesystem::path &path) {
    auto nativePath = path;
    const auto value = nativePath.make_preferred().u8string();
    return juce::File(juce::String::fromUTF8(reinterpret_cast<const char *>(value.data()), static_cast<int>(value.size())));
}
std::string launchExternalSampleEditor(juce::ChildProcess &process, const juce::File &editor, juce::File source,
                                       const juce::File &project, bool copy) {
    juce::StringArray arguments;
#if JUCE_MAC
    if (editor.isDirectory() && editor.hasFileExtension(".app"))
        arguments = juce::StringArray{"/usr/bin/open", "-a", editor.getFullPathName()};
    else
#endif
    if (editor.existsAsFile())
        arguments.add(editor.getFullPathName());
    else
        return "The configured Sample Editor could not be found.";

    if (copy) {
        const auto folder = project.getParentDirectory().getChildFile("audio/Edited").getChildFile(juce::Uuid().toString());
        const auto target = folder.getChildFile(source.getFileName());
        if (folder.createDirectory().failed() || !source.copyFileTo(target))
            return "The sample could not be copied for editing.";
        source = target;
    }
    arguments.add(source.getFullPathName());
    if (!process.start(arguments, 0))
        return "The configured Sample Editor could not be started.";
    return copy ? "Opened an editable copy of " + source.getFileName().toStdString() + "." : std::string{};
}
juce::File defaultUserLibraryFolder() {
    if (const auto home = juce::SystemStats::getEnvironmentVariable("ADI_HOME", {}); home.isNotEmpty())
        return juce::File::getCurrentWorkingDirectory().getChildFile(home).getChildFile("User Library");
#if JUCE_WINDOWS
    const auto parent = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
#else
    const auto parent = juce::File::getSpecialLocation(juce::File::userMusicDirectory);
#endif
    return parent == juce::File{} ? juce::File{} : parent.getChildFile("ADI").getChildFile("User Library");
}
bool hasStemAudio(const engine::TrackNode &track, const rows::Model &model) {
    if (track.kind != "midi" || track.frozen)
        return true;
    return std::any_of(model.devices.begin(), model.devices.end(), [&](const rows::Device &device) {
        const auto chain = std::find_if(model.deviceChains.begin(), model.deviceChains.end(),
                                        [&](const rows::DeviceChain &row) { return row.id == device.chainId; });
        if (chain == model.deviceChains.end() || chain->trackId != track.id)
            return false;
        const auto plugin = std::find_if(model.pluginRefs.begin(), model.pluginRefs.end(),
                                          [&](const rows::PluginRef &ref) { return ref.id == device.pluginRefId; });
        if (plugin != model.pluginRefs.end())
            return plugin->subtype != "midi_effect";
        return device.isRack && device.rackKind != "midi_effect";
    });
}
class CopyHistoryChoice final : public juce::FilePreviewComponent {
  public:
    CopyHistoryChoice() {
        setSize(160, 36);
        addAndMakeVisible(keepUndo_);
    }
    void selectedFileChanged(const juce::File &) override {}
    void resized() override { keepUndo_.setBounds(getLocalBounds().reduced(6).removeFromTop(26)); }
    bool keepUndoHistory() const { return keepUndo_.getToggleState(); }

  private:
    juce::ToggleButton keepUndo_{"Keep Undo history"};
};

class ProjectProgressWindow final : public juce::DocumentWindow {
  public:
    ProjectProgressWindow(const juce::String& title, const juce::File& file, juce::Component* previous)
        : juce::DocumentWindow(title, look::frame, juce::DocumentWindow::closeButton),
          body_(new Body(file.getFileName())) {
        setContentOwned(body_, true);
        setUsingNativeTitleBar(true);
        centreAroundComponent(previous, getWidth(), getHeight());
        setVisible(true);
    }
    void showStage(const juce::String& text, double progress = -1.0) {
        body_->status.setText(text, juce::dontSendNotification);
        body_->progress = progress;
    }
    bool cancelled() const noexcept { return body_->cancelled; }
    void disableCancel() { body_->cancel.setEnabled(false); }
    void closeButtonPressed() override { body_->requestCancel(); }
    void parentSizeChanged() override {
        DocumentWindow::parentSizeChanged();
        keepReachable(*this, false);
    }

  private:
    struct Body final : juce::Component {
        explicit Body(const juce::String& filename) {
            name.setText(filename, juce::dontSendNotification);
            progressBar.setPercentageDisplay(false);
            cancel.addShortcut(juce::KeyPress(juce::KeyPress::escapeKey));
            cancel.onClick = [this] { requestCancel(); };
            addAndMakeVisible(name);
            addAndMakeVisible(status);
            addAndMakeVisible(progressBar);
            addAndMakeVisible(cancel);
            setSize(390, 136);
        }
        void resized() override {
            auto area = getLocalBounds().reduced(14);
            name.setBounds(area.removeFromTop(23));
            status.setBounds(area.removeFromTop(23));
            progressBar.setBounds(area.removeFromTop(17));
            cancel.setBounds(area.removeFromBottom(29).removeFromRight(92));
        }
        void requestCancel() {
            cancelled = true;
            cancel.setEnabled(false);
        }
        juce::Label name, status;
        double progress = -1;
        juce::ProgressBar progressBar{progress};
        juce::TextButton cancel{"Cancel"};
        bool cancelled = false;
    };
    Body* body_;
};
// A headless test launch holds the real archive at its first ZIP checkpoint.
// The worker's deadline lets a blocking shutdown finish and report a failure.
struct QuitExportProbe {
    explicit QuitExportProbe(juce::File archive) : zip(std::move(archive)) {}
    const juce::File zip;
    std::binary_semaphore resume{0};
    std::atomic<bool> checkpoint{false}, watchdog{false};
    bool started = false, showingFinishing = true;
    int ownerTurns = 0;
    std::chrono::steady_clock::time_point closeRequested;
    std::string status;
};

class ScopedLoadingMarker {
public:
    ScopedLoadingMarker(LoadingGuard *guard, const std::filesystem::path &project) : guard_(guard) {
        if (guard_)
            guard_->arm(project);
    }
    ~ScopedLoadingMarker() {
        if (guard_)
            guard_->disarm();
    }
    ScopedLoadingMarker(const ScopedLoadingMarker &) = delete;
    ScopedLoadingMarker &operator=(const ScopedLoadingMarker &) = delete;
private:
    LoadingGuard *guard_;
};
} // namespace
class AdiApplication final : public juce::JUCEApplication,
                             private juce::Timer,
                             private juce::ChangeListener {
    struct ProjectPluginLoad {
        std::shared_ptr<LoadingGuard> guard = std::make_shared<LoadingGuard>(loadingMarkerFile(), true);
        std::shared_ptr<PluginHoldOff> holdOff = std::make_shared<PluginHoldOff>();
    };
    struct ExportPicker {
        std::uint64_t generation;
        std::filesystem::path project;
        juce::Component::SafePointer<ExportPage> page;
    };
    struct AudioExport {
        ExportChoices choices;
        std::filesystem::path output;
        std::optional<ConfirmedExportDestination> target;
        std::shared_ptr<render::HeavyJobLease> lease;
        std::chrono::steady_clock::time_point stopDeadline;
        bool documentLocked;
        bool rendering; // the render started: an end without a file is Done, not a problem before it
    };

  public:
    const juce::String getApplicationName() override { return "ADI"; }
    const juce::String getApplicationVersion() override { return ADI_VERSION_STRING; }
    // JUCE asks before initialise. Keep this first read, including any corrupt-file notice.
    bool moreThanOneInstanceAllowed() override {
        if (isTestLaunch(getCommandLineParameters()))
            return true; // WTS-01: never read the user's settings for a test launch.
        if (!settings_)
            settings_ = std::make_unique<settings::AppSettings>(settings::AppSettings::forApp(appdata::App::Daw));
        return settings_->get("window.allowMultipleInstances") == true;
    }
    void applyWindowRenderer() {
        if (auto *peer = window_ ? window_->getPeer() : nullptr) {
            const int engine = windowRenderer(peer->getAvailableRenderingEngines(), settings_->get("window.gpuRenderer") == true);
            if (engine >= 0 && engine != peer->getCurrentRenderingEngine())
                peer->setCurrentRenderingEngine(engine);
        }
    }
    void initialise(const juce::String &commandLine) override {
        const auto args = launchArguments(commandLine);
        juce::File project;
        for (int i = 0; i < args.size(); ++i) {
            const auto &a = args[i];
            if (a == "--no-audio")
                noAudio_ = true;
            else if (a == "--smoke-output" && i + 1 < args.size())
                smokeOutput_ = juce::File(args[++i].unquoted());
            else if (a == "--smoke-settings")
                smokeSettings_ = true; // the smoke renders the Settings window's Audio page
            else if (a == "--control-test")
                controlTest_ = true; // WTS-01: a test drives this instance (its API is WTS-05's)
            else if (a == "--quit-export-probe" && i + 1 < args.size())
                quitExportProbe_ = std::make_shared<QuitExportProbe>(juce::File(args[++i].unquoted()));
            else if (a == "--export-drop-probe" && i + 1 < args.size())
                exportDropProbe_ = juce::File(args[++i].unquoted());
#if JUCE_WINDOWS
            else if (a == "--export-native-probe")
                nativeExport_ = true;
#endif
            else if (a == "--export-doors-probe" && i + 1 < args.size())
                exportDoorsProbe_ = juce::File(args[++i].unquoted());
            else if (a == "--export-batch-probe" && i + 1 < args.size())
                exportBatchProbe_ = juce::File(args[++i].unquoted());
            else if (a.startsWithChar('-')) {
                setApplicationReturnValue(2);
                quit();
                return;
            } else
                project = juce::File::getCurrentWorkingDirectory().getChildFile(a);
        }
        // Smoke runs use an explicit project and isolated settings, never the user's.
        if (smokeOutput_ != juce::File{} && (!noAudio_ || project == juce::File{})) {
            setApplicationReturnValue(2);
            quit();
            return;
        }
        if (headlessProbe() && (!controlTest_ || !noAudio_ || project == juce::File{} || smokeOutput_ != juce::File{})) {
            std::fprintf(stderr, "ADI: a headless probe needs --control-test, --no-audio and a project file\n");
            setApplicationReturnValue(2);
            quit();
            return;
        }
        // WTS-01: a test launch keeps everything under ADI_HOME, never the user's folders. --control-test
        // refuses to start without it; a smoke run says so and keeps its settings beside its project
        // until CI's smoke step sets ADI_HOME, when it refuses too.
        const auto home = juce::SystemStats::getEnvironmentVariable("ADI_HOME", {});
        if (home.isEmpty()) {
            if (controlTest_) {
                std::fprintf(stderr, "ADI: --control-test needs ADI_HOME, a folder of its own for this instance\n");
                setApplicationReturnValue(2);
                quit();
                return;
            }
            if (smokeOutput_ != juce::File{})
                std::fprintf(stderr, "ADI: a smoke run without ADI_HOME keeps its settings beside its project\n");
        }
        if (nativeExport_ && (project.getFileName()!="fixture.adi" ||
                !project.getParentDirectory().getFileName().startsWith("export-probe-") ||
                project.getSiblingFile("home")!=juce::File::getCurrentWorkingDirectory().getChildFile(home))) {
            setApplicationReturnValue(2);
            quit();
            return;
        }
        if (!testLaunch() || !home.isEmpty())
            startupNotice_ = projectPlugins_.guard->beginStartup();
        if (smokeOutput_ != juce::File{})
            settings_ = std::make_unique<settings::AppSettings>(
                appdata::App::Daw, pathFromUtf8(project.getParentDirectory()
                                                    .getChildFile("smoke-settings.json")
                                                    .getFullPathName()
                                                    .toStdString()));
        else if (!settings_)
            settings_ = std::make_unique<settings::AppSettings>(
                settings::AppSettings::forApp(appdata::App::Daw));
        if (!testLaunch() || !home.isEmpty()) {
            diagnosticLog_.emplace(appdata::pathsFor(appdata::App::Daw).data, ADI_VERSION_STRING);
            refreshDiagnosticLog();
            // The opt-in itself comes from the settings we just read.
            projectPlugins_.guard->log = [this](const std::string &line) { diagnosticLog_->write("Startup", line); };
            projectPlugins_.guard->log("Begin settings");
            if (settings_->status() == settings::LoadStatus::CorruptKept ||
                settings_->status() == settings::LoadStatus::ForeignApp)
                startupProblem("ADI could not read settings.json — check the defaults in Settings.");
        }
        commands_ = std::make_unique<AppCommands>(*settings_);
        refreshCacheLimits();
        commands_->onEnvelopeLockChanged = [this] {
            if (settingsWindow_)
                settingsWindow_->panel().refreshValues();
        };
        syncControlHost();
        configurePluginSources();
        pluginSourcesKey_ = pluginSourcesKey();
        // The plug-in catalogue's service (DF-W34, N58); its first job starts once the window is open.
        if (smokeOutput_ == juce::File{} && !headlessProbe())
            startPluginCatalogue();
        manager_.addChangeListener(this);
        startTimer(20);
        if (testLaunch() || juce::ModifierKeys::getCurrentModifiersRealtime().isAltDown() ||
            !engine::recording_recovery::hasLaunchRegistry()) {
            openStartupProject(project);
        } else {
            startupProject_ = project;
            try {
                interruptedRecordings_ = std::async(std::launch::async, [project] {
                    auto takes = recording::discoverInterrupted();
                    if (project != juce::File{}) {
                        // The same file, not the same spelling. A take names its project as the database
                        // named it when the take was recorded (symbolic links followed on macOS and
                        // Linux), and the launch names it as it was typed or handed over: through a
                        // link, /var beside /private/var or a short (8.3) name the two differ as text,
                        // and the take was hidden from the very project it belongs to. Where the two
                        // cannot be compared as files (one is gone), the spelling decides, as before.
                        const auto requested = pathFromUtf8(project.getFullPathName().toStdString());
                        std::erase_if(takes, [&project, &requested](const auto &take) {
                            std::error_code unreadable;
                            const bool same = std::filesystem::equivalent(pathFromUtf8(take.sourceProject),
                                                                          requested, unreadable);
                            return unreadable ? juce::File(juce::String(take.sourceProject)) != project : !same;
                        });
                    }
                    return takes;
                });
            } catch (const std::system_error &) {
                openStartupProject(project);
            }
        }
    }
    bool startAfterFirstOpen() {
        // Recovery can leave no document while Settings still owns a MIDI table.
        if (std::exchange(startedAfterFirstOpen_, true))
            return false;
        auto &launch = *projectPlugins_.guard;
        if (headlessProbe()) {
            launch.started();
            showStartupNotice();
            return true;
        }
        startLibrary();
        // The catalogue the first project read is listed at once; an Incremental discovery then finds
        // what was installed or removed since, in the background (engine-win's N58 handoff).
        if (catalogue_) {
            // SC-327: Alt held as ADI starts skips the scan, to get past a plug-in that takes it down.
            const bool skip = juce::ModifierKeys::getCurrentModifiersRealtime().isAltDown();
            auto opening = root_ && document_->store().upgradedFromMinor() ? root_->error() : std::string{};
            if (!skip && !opening.empty())
                startupScanNotice_ = StartupScanNotice{std::move(opening)};
            if (!skip) launch.step("scan");
            catalogue_->startup(skip);
            if (!skip && !catalogue_->running() && !catalogue_->state().listing.complete)
                startupProblem(pluginScanStatus(catalogue_->state()));
            if (!catalogue_->running())
                startupScanNotice_.reset();
            if (!skip)
                discoverAfter();
            else if (root_)
                root_->say(withWarning(std::move(opening), pluginScanStatus(catalogue_->state())));
        }
        // The MIDI ports (SRF-05): listed and opened by the Settings' MIDI Ports; never in a smoke run.
        if (smokeOutput_ == juce::File{}) {
            launch.step("midi", {}, catalogue_ && catalogue_->running());
            // A port's record keeps its name, and follows the port to a new identifier (N61): written and
            // saved as a switch is.
            midiPorts_ = std::make_unique<MidiPortHost>([this] { return settings_->get("midi.ports"); },
                                                        [this](const settings::Value &ports) {
                                                            std::string why;
                                                            if (!settings_->set("midi.ports", ports,
                                                                                {settings::Actor::User, {},
                                                                                 juce::Time::currentTimeMillis() * 1000},
                                                                                why))
                                                                return false;
                                                            (void)settings_->save(why);
                                                            return true;
                                                        }, [this] {
                                                            return settings_->get(settings::kNewMidiInputTrackKey).get<bool>();
                                                        }, [&launch](const std::string &name) { launch.progress(name); });
            for (const auto &port : midiPorts_->ports())
                if (!port.open && (port.switches.track || (port.input && port.switches.remote))) {
                    startupProblem("ADI could not open MIDI port “" + port.name + "” — check Settings > Tempo & MIDI.");
                    break;
                }
            midiPorts_->setFeed(&midiFeed_);
            midiPorts_->setOutputFeed(&midiOutputFeed_);
            midiPorts_->onInputsChanged = [this] {
                if (document_)
                    document_->session().resetMidiInput();
            };
            // A port plugged in or out, or a switch thrown: the Settings' table follows.
            // Posted: a refresh can run inside a Settings row's own commit, which the page must outlive.
            midiPorts_->onChange = [this] {
                if (root_)
                    root_->mark(DirtySet::Content);
                juce::MessageManager::callAsync([this] {
                    if (juce::JUCEApplicationBase::getInstance() != this)
                        return;
                    if (root_)
                        refreshMidiInputPorts(*root_);
                    if (!settingsWindow_)
                        return;
                    auto &panel = settingsWindow_->panel();
                    if (auto *table = dynamic_cast<MidiPortsTable *>(panel.midiPortsTable())) {
                        table->rebuild();
                        if (panel.page() == "Tempo & MIDI" && !panel.finding())
                            panel.relayout(); // its height may have changed; its rows and scroll stay
                    }
                });
            };
            // The first project's window was installed before this host existed, and the host listed its
            // ports in its constructor, before onChange was bound: the window is given the ports now.
            // Without this the Mixer's MIDI From offered none, and a track routed from or to a port read
            // "Unavailable", until a port was plugged in or a switch was thrown.
            if (root_) {
                refreshMidiInputPorts(*root_);
                root_->mark(DirtySet::Content);
            }
        }
        showStartupNotice();
        if (catalogue_ && catalogue_->running()) {
            launch.step("scan", {}, true);
            startupScanJob_ = catalogue_->job();
        } else {
            launch.started();
        }
        return true;
    }
    void startupProblem(const std::string &message) {
        if (diagnosticLog_) diagnosticLog_->write("Startup", message);
        if (startupNotice_.empty()) startupNotice_ = message;
    }
    void showStartupNotice() {
        if (root_ && !startupNotice_.empty())
            root_->say(std::exchange(startupNotice_, {}));
    }
    void refreshMidiInputPorts(AdiRootComponent &root) const {
        root.midiInputPorts.clear();
        if (midiPorts_)
            for (const auto &port : midiPorts_->ports())
                if (port.input && port.open && port.switches.track)
                    root.midiInputPorts.push_back({port.id, port.name});
        root.mixer.repaint();
        root.mixerView.repaint();
    }
    // The browser's Samples and Places (D1): the library index (#102) at its app-data file, on one
    // background owner. Folder changes cancel any superseded request and queue the new list on the
    // same owner, so a walk never blocks Settings or races another writer of the same index. An
    // empty User Library setting uses the default folder.
    static constexpr auto kLibraryRescanStatus = "Rescanning the library.";
    struct LibraryRequest {
        std::vector<LibraryFolder> folders;
        bool hashing = false;
        std::stop_token stop;
    };
    struct TagChange {
        std::string volume, relative, tag;
        bool assigned;
    };
    struct LibraryOwner {
        std::mutex mutex;
        std::condition_variable wake;
        std::optional<LibraryRequest> pending;
        std::vector<TagChange> tags; // authored edits survive cancellation of a scan
        std::stop_source cancel;
        bool stop = false, scanning = false;
    };
    std::filesystem::path userLibraryPath() const {
        const auto setting = settings_->get("library.userLibrary");
        if (setting.is_string() && !setting.get_ref<const std::string &>().empty())
            return pathFromUtf8(setting.get<std::string>());
        const auto folder = defaultUserLibraryFolder();
        return folder == juce::File{} ? std::filesystem::path{}
                                      : pathFromUtf8(folder.getFullPathName().toStdString());
    }
    void refreshDevicePresets() {
        if (!root_)
            return;
        try {
            auto entries = preset::list(userLibraryPath());
            root_->browser.setDevicePresets(entries);
            if (appControl_) appControl_->setCataloguePresets(entries);
        } catch (const std::exception &e) {
            root_->say(e.what());
        }
    }
    void editBrowserFolders(std::span<const std::filesystem::path> folders, ContentFolderEdit edit) {
        const auto current = settings_->get(kContentFolders);
        const auto updated = editContentFolders(current, folders, edit);
        if (current == updated) return;
        std::string error;
        if (!settings_->set(kContentFolders, updated, {settings::Actor::User, {}, juce::Time::currentTimeMillis() * 1000}, error)) {
            report(error);
            return;
        }
        startLibrary();
        if (settingsWindow_) settingsWindow_->panel().refreshValues();
        if (!settings_->save(error)) report(error);
    }
    // SC-142: a Place that has gone is located again; its entry in the settings takes the new folder.
    void relocateBrowserFolder(const std::filesystem::path &gone, const std::filesystem::path &found) {
        const auto current = settings_->get(kContentFolders);
        const auto updated = relocateContentFolder(current, gone, found);
        if (current == updated) {
            // A restored drive can put the Place back at its original path.
            startLibrary();
            return;
        }
        std::string error;
        if (!settings_->set(kContentFolders, updated, {settings::Actor::User, {}, juce::Time::currentTimeMillis() * 1000}, error)) {
            report(error);
            return;
        }
        startLibrary();
        if (settingsWindow_) settingsWindow_->panel().refreshValues();
        if (!settings_->save(error)) report(error);
    }
    void chooseBrowserFolder(std::optional<std::filesystem::path> gone = std::nullopt) {
        if (chooser_ || presetChooser_) {
            report(gone ? "Close the current file chooser before locating a folder."
                        : "Close the current file chooser before adding a folder.");
            return;
        }
        auto start = juce::File::getSpecialLocation(juce::File::userHomeDirectory);
        const auto folders = settings_->get(kContentFolders);
        if (!folders.empty() && folders.back().is_string()) {
            const auto last = juce::String::fromUTF8(folders.back().get_ref<const std::string &>().c_str());
            if (last.isNotEmpty()) {
                const auto previous = juce::File::getCurrentWorkingDirectory().getChildFile(last);
                if (previous.isDirectory()) start = previous;
            }
        }
        // Locating starts beside where the folder was, when that still exists.
        if (gone) {
            if (const auto beside = fileFromPath(gone->parent_path()); beside.isDirectory())
                start = beside;
        }
        chooser_ = std::make_unique<juce::FileChooser>(gone ? "Locate the sample folder" : "Add a sample folder", start);
        const int flags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories;
        chooser_->launchAsync(flags, [this, gone](const juce::FileChooser &chooser) {
            const auto picked = chooser.getResult();
            juce::MessageManager::callAsync([this, picked, gone] {
                if (juce::JUCEApplicationBase::getInstance() != this) return;
                chooser_.reset();
                if (!picked.isDirectory()) return;
                const auto path = pathFromUtf8(picked.getFullPathName().toStdString());
                if (gone)
                    relocateBrowserFolder(*gone, path);
                else
                    editBrowserFolders(std::span{&path, 1}, ContentFolderEdit::Add);
            });
        });
    }
    void startLibrary(bool rescan = false) {
        const auto file = appdata::libraryIndexFile();
        const auto user = settings_->get("library.userLibrary");
        const auto added = settings_->get(kContentFolders);
        const auto background = settings_->get("library.backgroundIndexing");
        const auto preferences = settings::Value::array({user, added, background});
        if (!rescan && preferences == libraryPreferences_)
            return;
        libraryPreferences_ = preferences;
        std::vector<LibraryFolder> folders;
#ifdef ADI_STARTER_DRUMS_RELATIVE
        const auto executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
        auto starterDrums = starterDrumsDirectory(pathFromUtf8(executable.getFullPathName().toStdString()),
                                                  pathFromUtf8(ADI_STARTER_DRUMS_RELATIVE));
        if (!starterDrums.empty())
            folders.push_back({"Starter Drums", std::move(starterDrums), false, true});
#endif
        auto userLibrary = userLibraryPath();
        if (!userLibrary.empty() && user == "" && !file.empty() && smokeOutput_ == juce::File{}) {
            std::string why;
            if (!provisionDefaultUserLibrary(userLibrary, why)) {
                userLibrary.clear();
                if (root_)
                    root_->say(why);
            }
        }
        if (!userLibrary.empty())
            folders.push_back({"User Library", std::move(userLibrary), true});
        if (added.is_array())
            for (const auto &folder : added)
                if (folder.is_string() && !folder.get<std::string>().empty()) {
                    const auto path = pathFromUtf8(folder.get<std::string>());
                    folders.push_back({media::pathUtf8(path.filename().empty() ? path.parent_path().filename()
                                                                               : path.filename()),
                                       path});
                }
        if (file.empty() || smokeOutput_ != juce::File{} || (folders.empty() && !libraryOwner_)) {
            pendingPlaces_.clear();
            libraryReady_ = true;
            if (root_) {
                root_->browser.setLibrarySnapshot(library_, true);
                if (rescan)
                    root_->say(file.empty() ? "The library index location is unavailable."
                                            : "No sample folders are available to rescan.");
            }
            return;
        }
        if (!libraryOwner_)
            startLibraryWorker(file);
        libraryReady_ = false;
        pendingPlaces_ = folders;
        if (root_) {
            root_->browser.setLibrarySnapshot(library_, false, pendingPlaces_);
            if (rescan) root_->say(kLibraryRescanStatus);
        }
        {
            std::lock_guard lock(libraryOwner_->mutex);
            libraryOwner_->cancel.request_stop();
            libraryOwner_->cancel = std::stop_source{};
            libraryOwner_->pending = LibraryRequest{std::move(folders), !background.is_boolean() || background.get<bool>(),
                                                     libraryOwner_->cancel.get_token()};
        }
        libraryOwner_->wake.notify_one();
    }
    void startLibraryWorker(const std::filesystem::path &file) {
        auto owner = libraryOwner_ = std::make_shared<LibraryOwner>();
        libraryThread_ = std::thread([this, owner, file] {
            std::unique_ptr<library::Index> index;
            bool hashing = false;
            for (;;) {
                LibraryRequest request;
                std::vector<TagChange> tags;
                {
                    std::unique_lock lock(owner->mutex);
                    owner->wake.wait(lock, [&owner] { return owner->stop || owner->pending.has_value(); });
                    if (owner->stop && owner->tags.empty())
                        return;
                    tags.swap(owner->tags);
                    if (!owner->pending)
                        return;
                    request = std::move(*owner->pending);
                    owner->pending.reset();
                    owner->scanning = true;
                }
                LibraryListing listing;
                std::string tagError;
                try {
                    for (const auto &change : tags) {
                        if (!index) {
                            tagError = "The library index is unavailable.";
                            break;
                        }
                        std::string error;
                        if (!index->editTag(change.volume, change.relative, change.tag, change.assigned, error))
                            tagError = std::move(error);
                    }
                    if (index && hashing != request.hashing) {
                        if (request.hashing)
                            index->start();
                        else
                            index->cancel();
                        hashing = request.hashing;
                    }
                    if (!request.folders.empty() && !request.stop.stop_requested()) {
                        if (!index) {
                            std::string error;
                            index = library::Index::open(file, error, request.hashing);
                            hashing = request.hashing;
                            if (!index)
                                listing.error = "The library index could not be opened: " + error;
                        }
                        if (index) {
                            library::MarkerVolumeProvider volumes;
                            listing = scanLibrary(*index, request.folders, volumes, request.stop);
                        }
                    }
                } catch (const std::exception &e) {
                    listing.error = std::string("The library could not be indexed: ") + e.what();
                }
                if (!tagError.empty())
                    listing.error = std::move(tagError);
                std::shared_ptr<const BrowserLibrarySnapshot> snapshot;
                std::string searchError;
                if (!request.stop.stop_requested()) {
                    try {
                        snapshot = std::make_shared<const BrowserLibrarySnapshot>(std::move(listing));
                    } catch (const std::exception &error) {
                        searchError = std::string("The library search index could not be built: ") + error.what();
                    }
                }
                {
                    std::lock_guard lock(owner->mutex);
                    owner->scanning = false;
                }
                if (!request.stop.stop_requested())
                    juce::MessageManager::callAsync([this, stop = request.stop, found = std::move(snapshot),
                                                    error = std::move(searchError)] {
                        if (stop.stop_requested() || juce::JUCEApplicationBase::getInstance() != this)
                            return;
                        if (found) library_ = found;
                        pendingPlaces_.clear();
                        libraryReady_ = true;
                        if (root_) {
                            root_->browser.setLibrarySnapshot(library_, true);
                            const auto &problem = found ? found->listing().error : error;
                            if (!problem.empty())
                                root_->say(problem);
                            else if (root_->error() == kLibraryRescanStatus)
                                root_->say("Library rescan complete.");
                        }
                    });
            }
        });
    }
    // The options remain editable until a destination is confirmed. During
    // the export this window owns input, and its Cancel remains available.
    void openExport(const ExportChoices &initial) {
        if (exportStopPrompt_ || exportAfterStop_) return;
        if (exportWindow_) {
            // A visible or rendering page keeps its state. Reopen a hidden page with the current range.
            if (exportWindow_->isVisible() || audioExport_) {
                if (exportPage_ && document_ && !audioExport_) // the song may have moved (Save As)
                    exportPage_->setDefaultDestination(defaultExportDestination(exportPage_->choices()),
                                                       document_->store().path().parent_path());
                exportWindow_->setVisible(true);
                exportWindow_->toFront(true);
                return;
            }
            closeExport();
        }
        if (!document_ || !root_ || projectOpen_ || projectSave_ || installingDocument_)
            return;
        const auto &transport = document_->mailbox();
        if (transport.playing() || transport.desiredPlaying()) {
            auto *prompt = new juce::AlertWindow("Export Audio/Video", "This action will stop audio. Proceed?",
                                                 juce::MessageBoxIconType::QuestionIcon, window_.get());
            prompt->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey));
            prompt->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
            exportStopPrompt_ = prompt;
            prompt->enterModalState(true, juce::ModalCallbackFunction::create(
                [this, generation = installGeneration_, initial](int answer) {
                    if (answer != 1 || juce::JUCEApplicationBase::getInstance() != this ||
                        generation != installGeneration_ || !document_ || !root_ || projectOpen_ || projectSave_)
                        return;
                    // A second Stop would rewind if playback ended during the question.
                    if (document_->mailbox().desiredPlaying() && !root_->command(AppCommands::Stop)) return;
                    exportAfterStop_ = initial;
                    exportStopDeadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                }), true);
            return;
        }
        showExportOptions(initial);
    }
    void pollExportStop() {
        if (!exportAfterStop_) return;
        if (!root_ || projectOpen_ || projectSave_ || installingDocument_ || quitAfterExport_) {
            exportAfterStop_.reset();
            return;
        }
        if (document_->mailbox().desiredPlaying() || !document_->exportTransportStopped()) {
            if (std::chrono::steady_clock::now() < exportStopDeadline_) return;
            exportAfterStop_.reset();
            root_->say("Playback did not stop. Try exporting again.");
            return;
        }
        const auto initial = std::move(*exportAfterStop_);
        exportAfterStop_.reset();
        showExportOptions(initial);
    }
    void showExportOptions(const ExportChoices &initial) {
        // Rendered Track: the tracks in the lanes' order, as the Arrangement shows them.
        std::vector<ExportTrack> tracks;
        std::vector<textproj::Meter> meters;
        const auto selected = root_->arrangement.geometry.selectedTracks(root_->reader());
        const auto rows = root_->arrangement.geometry.rows(root_->reader());
        for (std::size_t at = 0; at < rows.size(); ++at) {
            const auto &row = rows[at];
            const auto &track = *row.track;
            if (track.kind == "vca")
                continue;
            ExportTrack line{track.kind == "master" ? 0 : track.id, displayName(track.name, row.number()),
                             std::find(selected.begin(), selected.end(), track.id) != selected.end(),
                             hasStemAudio(track, document_->session().model())};
            // The advanced side's list: kind, depth under groups, the colour the Arrangement shows, frozen.
            line.kind = track.kind;
            line.depth = static_cast<int>(row.place.depth);
            line.colour = root_->arrangement.colourFor(at).getARGB();
            line.frozen = track.frozen;
            line.hardwareMidi = track.midiOutput.has_value();
            tracks.push_back(std::move(line));
        }
        meters = root_->reader().meters();
        // The page's surroundings: the three ranges, the project's rate, the tempo for the time and size, the
        // file it writes until Choose... picks another, and what would make that file differ from what plays.
        auto choices = exportPreferences_.open(initial, *settings_);
        ExportSurroundings around;
        const auto ranges = root_->exportRanges();
        around.loop = ranges.loop;
        around.selection = ranges.selection;
        around.song = ranges.song;
        if (const auto current = document_->view().current()) {
            around.projectRate = current->sampleRate > 0 ? static_cast<int>(current->sampleRate) : 0;
            if (current->tempo)
                around.secondsAt = [tempo = current->tempo](std::int64_t tick) { return tempo->ticksToSeconds(tick); };
        }
        const auto &song = document_->store().path();
        around.songFolder = song.parent_path();
        around.destination = defaultExportDestination(choices);
        if (const auto current = document_->view().current()) {
            for (const auto &locator : locatorsOf(*current))
                around.locators.emplace_back(locator.name, locator.pos);
            if (current->tempo)
                around.tempoAt = [tempo = current->tempo](std::int64_t tick) { return tempo->bpmAt(tick); };
        }
        try {
            around.songName = document_->store().db().execAndGet("SELECT name FROM project WHERE id=1").getString();
        } catch (const std::exception &) {
        }
        if (around.songName.empty())
            around.songName = media::pathUtf8(song.stem());
        around.beforeItStarts = [this](const ExportChoices &c) {
            std::vector<ExportNotice> notices;
            if (!document_ || !root_)
                return notices;
            if (c.batch.advanced) {
                // Each source alone: one that cannot be rendered is left out, by name, with its files.
                const auto shown = shownTrackNames(root_->reader());
                const auto files = exportPartsOn(c.batch).size() * exportFormatsOn(c.batch).size();
                for (const auto id : c.batch.sources) {
                    const render::Source source{id, engine::OfflineTap::PostFader};
                    const auto why = render::offlineAdmissionError(document_->session(), std::span(&source, 1),
                                                                   render::OfflineAdmission::Foreground, shown);
                    if (why.empty())
                        continue;
                    // The line left out by its own name, then why: a group or Main is left out for the track
                    // that feeds it.
                    const auto reason = why.substr(0, why.find('\n'));
                    const auto line = exportTrackName(c.batch, id);
                    notices.push_back({line + (files == 1 ? " is left out (1 file): " : " is left out (" + std::to_string(files) + " files): ") + reason,
                                       false, std::optional<std::int64_t>(id)});
                }
                std::vector<render::Source> sources;
                for (const auto id : exportSourcesOn(c.batch))
                    sources.push_back({id, engine::OfflineTap::PostFader});
                for (const auto &name : render::unavailableForExport(document_->session(), sources))
                    notices.push_back({"\"" + name + "\" could not be loaded and is left out of the files, as it is in playback.",
                                       false, std::nullopt});
                for (const auto &name : render::unplayableForExport(document_->session(), sources))
                    notices.push_back({"\"" + name + "\" cannot play yet and is left out of the files, as it is in playback.",
                                       false, std::nullopt});
                return notices;
            }
            // What keeps Export back on the Simple side is the admission's (below); this says what is left out.
            const auto sources = exportSources(c);
            for (const auto &name : render::unavailableForExport(document_->session(), sources))
                notices.push_back({"\"" + name + "\" could not be loaded and is left out of the file, as it is in playback.",
                                   false, std::nullopt});
            // SC-689: a rack that cannot play yet, left out as playback leaves it out.
            for (const auto &name : render::unplayableForExport(document_->session(), sources))
                notices.push_back({"\"" + name + "\" cannot play yet and is left out of the file, as it is in playback.",
                                   false, std::nullopt});
            return notices;
        };
        around.admission = [this](const ExportChoices &c) { return exportAdmissionError(c); };
        auto page = std::make_unique<ExportPage>(std::move(choices), std::move(tracks), std::move(meters),
                                                 std::move(around));
        exportPage_ = page.get();
        // A file chosen for this song on the last page is chosen still, where its folder is.
        std::error_code missing;
        if (exportChosenFor_ == song && std::filesystem::is_directory(exportChosen_.parent_path(), missing))
            page->setDestination(exportChosen_);
        page->onCancel = [this] {
            if (audioExport_) {
                requestAudioExportCancel();
                return;
            }
            exportWindow_->setVisible(false);
        };
        page->onChoose = [this] {
            if (exportPage_)
                chooseExportFile(exportPage_->choices());
        };
        page->onChooseFolder = [this] { chooseExportFolder(); };
        loadExportPresets();
        page->setPresets(&exportPresets_);
        page->onPresetsChanged = [this] { saveExportPresets(); };
        page->onExport = [this](const ExportChoices &c) {
            if (!exportPage_ || !document_ || chooser_ || presetChooser_ || exportReplacementPrompt_ || audioExport_)
                return;
            if (c.batch.advanced) {
                // The advanced side writes many files into its folder, each named by the pattern; a name
                // already there gets a number or stops the export, as "If a file exists" says.
                std::error_code folderGone;
                if (!std::filesystem::is_directory(c.batch.folder, folderGone)) {
                    reportAudioExport("The folder " + media::pathUtf8(c.batch.folder) + " is not there. Choose another.");
                    return;
                }
                beginAudioExport(c, c.batch.folder / "export.wav", std::nullopt);
                return;
            }
            const ExportPicker origin{installGeneration_, document_->store().path(), exportPage_};
            exportPage_->setDefaultDestination(defaultExportDestination(c), document_->store().path().parent_path());
            const auto file = juce::File(juce::String::fromUTF8(media::pathUtf8(exportPage_->destination()).c_str()));
            acceptExportDestination(c, file, c.tracks != ExportTracks::One, origin);
        };
        exportWindow_ = std::make_unique<AudioExportWindow>(std::move(page), window_.get(), nativeExport_ || !headlessProbe());
        exportWindow_->onClose = [this] {
            if (exportPage_ && exportPage_->onCancel)
                exportPage_->onCancel();
        };
        exportWindow_->setVisible(true);
    }
    void closeExport() {
        exportAfterStop_.reset();
        if (exportStopPrompt_) delete exportStopPrompt_.getComponent();
        exportReplacementPrompt_.reset();
        if (exportPage_) {
            exportPreferences_.remember(exportPage_->choices());
            if (exportPage_->destinationChosen() && document_) {
                exportChosen_ = exportPage_->destination();
                exportChosenFor_ = document_->store().path();
            }
        }
        exportPage_ = nullptr;
        exportWindow_.reset();
    }
    // Choose... on the page: the save dialog, opened at the file the page shows; the file chosen becomes the
    // page's, and Export writes it (asking first when it is already there).
    void chooseExportFile(const ExportChoices &c) {
        if (chooser_ || presetChooser_ || exportReplacementPrompt_ || audioExport_ || !document_ || !exportPage_)
            return;
        const auto shown = juce::File(juce::String::fromUTF8(media::pathUtf8(exportPage_->destination()).c_str()));
        const bool batch = c.tracks != ExportTracks::One;
        const auto suffix = exportSuffix(c);
        chooser_ = std::make_unique<juce::FileChooser>(batch ? "Name the Exported Tracks" : "Export Audio", shown,
                                                       juce::String("*") + suffix);
        const ExportPicker origin{installGeneration_, document_->store().path(), exportPage_};
        const int flags = juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles;
        chooser_->launchAsync(flags, [this, suffix, origin](const juce::FileChooser &chosen) {
            const auto file = chosen.getResult();
            juce::MessageManager::callAsync([this, suffix, origin, file, picker = &chosen] {
                if (juce::JUCEApplicationBase::getInstance() != this || chooser_.get() != picker)
                    return;
                chooser_.reset();
                if (file != juce::File{} && ownsExportPicker(origin))
                    exportPage_->setDestination(pathFromUtf8(withExtension(file, suffix.c_str() + 1).getFullPathName().toStdString()));
            });
        });
    }
    // Choose... on the advanced side: the folder its files go into.
    void chooseExportFolder() {
        if (chooser_ || presetChooser_ || exportReplacementPrompt_ || audioExport_ || !document_ || !exportPage_)
            return;
        const auto shown = juce::File(juce::String::fromUTF8(media::pathUtf8(exportPage_->choices().batch.folder).c_str()));
        chooser_ = std::make_unique<juce::FileChooser>("Choose the Folder for the Exported Files", shown);
        const ExportPicker origin{installGeneration_, document_->store().path(), exportPage_};
        const int flags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories;
        chooser_->launchAsync(flags, [this, origin](const juce::FileChooser &chosen) {
            const auto folder = chosen.getResult();
            juce::MessageManager::callAsync([this, origin, folder, picker = &chosen] {
                if (juce::JUCEApplicationBase::getInstance() != this || chooser_.get() != picker)
                    return;
                chooser_.reset();
                if (folder != juce::File{} && folder.isDirectory() && ownsExportPicker(origin))
                    exportPage_->setFolder(pathFromUtf8(folder.getFullPathName().toStdString()));
            });
        });
    }
    // The user's export presets: one file in the app's data (ADR-0205 d9), read when the page opens.
    std::filesystem::path exportPresetsFile() const {
        return appdata::pathsFor(appdata::App::Daw).data / "export-presets.json";
    }
    void loadExportPresets() {
        const auto file = exportPresetsFile();
        std::error_code missing;
        const bool there = std::filesystem::exists(file, missing);
        std::ifstream in(file, std::ios::binary);
        exportPresets_.load(in ? std::string(std::istreambuf_iterator<char>(in), {}) : std::string());
        // A file that is there but cannot be opened is as unreadable as one that cannot be parsed.
        if (there && (!in || in.bad()))
            exportPresets_.markUnreadable();
    }
    // The fade editor's saved fades (sheet fades-1, 3): one file in the app's data, as the export presets,
    // read when a song's window opens and written whenever the editor changes them.
    std::filesystem::path fadePresetsFile() const {
        return appdata::pathsFor(appdata::App::Daw).data / "fade-presets.json";
    }
    void loadFadePresets() {
        const auto file = fadePresetsFile();
        std::error_code missing;
        const bool there = std::filesystem::exists(file, missing);
        std::ifstream in(file, std::ios::binary);
        fadePresets_.load(in ? std::string(std::istreambuf_iterator<char>(in), {}) : std::string());
        // A file that is there but cannot be opened is as unreadable as one that cannot be parsed.
        if (there && (!in || in.bad()))
            fadePresets_.markUnreadable();
    }
    void saveFadePresets() {
        // A presets file that could not be read is never written over (the editor refuses first; this is any
        // other way in).
        if (fadePresets_.unreadable()) {
            if (root_)
                root_->say(FadePresets::kUnreadableRefusal);
            return;
        }
        const auto file = fadePresetsFile();
        std::error_code error;
        std::filesystem::create_directories(file.parent_path(), error);
        auto temporary = file;
        temporary += ".new";
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            out << fadePresets_.dump();
            out.close();
            if (!out) {
                std::filesystem::remove(temporary, error); // no half-written file left beside
                if (root_)
                    root_->say("The fade presets could not be saved.");
                return;
            }
        }
        std::filesystem::rename(temporary, file, error);
        if (error) {
            std::error_code removed;
            std::filesystem::remove(temporary, removed);
            if (root_)
                root_->say("The fade presets could not be saved: " + error.message());
        }
    }
    void saveExportPresets() {
        // A presets file that could not be read is never written over: it may hold presets this build cannot
        // read. The page has said so already; say it here too for any other way in.
        if (exportPresets_.unreadable()) {
            if (root_)
                root_->say(ExportPresets::kUnreadableRefusal);
            return;
        }
        // Written beside, then put in place, so a failed write leaves the presets as they were.
        const auto file = exportPresetsFile();
        std::error_code error;
        std::filesystem::create_directories(file.parent_path(), error);
        auto temporary = file;
        temporary += ".new";
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            out << exportPresets_.dump();
            out.close();
            if (!out) {
                std::filesystem::remove(temporary, error); // no half-written file left beside
                if (root_)
                    root_->say("The export presets could not be saved.");
                return;
            }
        }
        std::filesystem::rename(temporary, file, error);
        if (error) {
            std::error_code removed;
            std::filesystem::remove(temporary, removed);
            if (root_)
                root_->say("The export presets could not be saved: " + error.message());
        }
    }
    static std::string exportSuffix(const ExportChoices &c) {
        if (c.encodeMp3 && !c.encodePcm)
            return ".mp3";
        return c.fileType == "FLAC" ? ".flac" : c.fileType == "AAC" ? ".m4a" : render::pcmSuffix(exportContainer(c));
    }
    bool ownsExportPicker(const ExportPicker &origin) const {
        return document_ && !projectOpen_ && !projectSave_ && !installingDocument_ && !audioExport_ &&
               !quitAfterExport_ && !pluginStateQuit_.pending() && origin.generation == installGeneration_ &&
               origin.project == document_->store().path() && origin.page && origin.page.getComponent() == exportPage_ &&
               exportWindow_->isVisible();
    }
    // The sources an export renders: on the advanced side the ticked ones not left out; on the Simple side the
    // one track, or every track a batch asks for (those with no audio stem too, so a hardware-only track is
    // named before the render).
    static std::vector<render::Source> exportSources(const ExportChoices &c) {
        std::vector<render::Source> sources;
        if (c.batch.advanced) {
            for (const auto track : exportSourcesOn(c.batch))
                sources.push_back({track, engine::OfflineTap::PostFader});
        } else if (c.tracks == ExportTracks::One) {
            sources.push_back({c.track, engine::OfflineTap::PostFader});
        } else {
            sources.reserve(c.batchAdmissionTracks.size());
            for (const auto track : c.batchAdmissionTracks)
                sources.push_back({track, engine::OfflineTap::PostFader});
        }
        return sources;
    }
    std::string exportAdmissionError(const ExportChoices &c) {
        if (!document_ || !root_)
            return {};
        auto error = render::offlineAdmissionError(document_->session(), exportSources(c),
                                                   render::OfflineAdmission::Foreground, shownTrackNames(root_->reader()));
        if (error.empty() && !c.batch.advanced && c.tracks != ExportTracks::One && c.stemTracks.empty())
            return kExportNoAudioTracks;
        return error;
    }
    // The file the page writes until Choose... picks one: the song's name in the render folder.
    std::filesystem::path defaultExportDestination(const ExportChoices &c) const {
        const auto &song = document_->store().path();
        auto file = exportPreferences_.folder(*settings_, song.parent_path()) / song.stem();
        file += exportSuffix(c);
        return file;
    }
    void reportAudioExport(const std::string &message) {
        // Nothing has run: the page stays as it was set up and lists the problem under "Before it starts".
        if (exportPage_)
            exportPage_->showProblem(message);
        if (root_)
            root_->say(message);
    }
    void acceptExportDestination(const ExportChoices &c, const juce::File &file, bool batch, const ExportPicker &origin) {
        try {
            const auto output = pathFromUtf8(file.getFullPathName().toStdString());
            const auto stem = file.getFileNameWithoutExtension().toStdString();
            render::validateOutputName(output);
            if (render::resolveName(literalTemplate(stem), {}) != stem) {
                reportAudioExport("The export file cannot be named \"" + stem + "\". Choose another name.");
                return;
            }
            const auto target = batch ? std::nullopt : std::optional{confirmExportDestination(output)};
            if (!target || !target->existing) {
                beginAudioExport(c, output, target);
                return;
            }
            const auto options = juce::MessageBoxOptions()
                                     .withIconType(juce::MessageBoxIconType::WarningIcon)
                                     .withTitle("Replace the exported file?")
                                     .withMessage(file.getFileName() + " already exists. Replace it with this export?")
                                     .withButton(juce::MessageBoxButtonOptions("Cancel", 0)
                                                     .withRole(juce::MessageBoxButtonRole::cancel))
                                     .withButton(juce::MessageBoxButtonOptions("Replace", 1)
                                                     .withRole(juce::MessageBoxButtonRole::destroy))
                                     .withAssociatedComponent(exportWindow_.get());
            exportReplacementPrompt_.emplace(juce::AlertWindow::showScopedAsync(options, [this, c, origin, target](int answer) {
                juce::MessageManager::callAsync([this, c, origin, target, answer] {
                    if (juce::JUCEApplicationBase::getInstance() != this || !origin.page ||
                        origin.generation != installGeneration_ || origin.page.getComponent() != exportPage_)
                        return;
                    exportReplacementPrompt_.reset();
                    if (answer == 1 && ownsExportPicker(origin))
                        beginAudioExport(c, target->path, target);
                });
            }));
        } catch (const std::exception &e) {
            reportAudioExport(std::string("The export could not start: ") + e.what());
        }
    }
    void beginAudioExport(const ExportChoices &c, const std::filesystem::path &output,
                          const std::optional<ConfirmedExportDestination> &target) {
        if (audioExport_ || !document_ || !root_ || !exportPage_)
            return;
        if (root_->capturing()) {
            reportAudioExport("Wait for the audio import to finish before exporting.");
            return;
        }
        if (chooser_ || chooserHistory_ || presetChooser_ || replaceProjectPrompt_) {
            reportAudioExport("Close the open file dialog before exporting.");
            return;
        }
        if (export_.joinable()) {
            reportAudioExport("Wait for Collect and Export to finish before exporting audio.");
            return;
        }
        try {
            if (const auto error = exportAdmissionError(c); !error.empty()) {
                reportAudioExport(error);
                return;
            }
            // The user's export wins over a running timed backup, which is
            // queued again and runs after the export.
            yieldProjectBackup();
            if (!document_->beginExport()) {
                reportAudioExport(document_->error());
                return;
            }
            try {
                audioExport_.emplace(AudioExport{c, output, target, document_->exportLease(), {}, true, false});
            } catch (...) {
                document_->endExport();
                throw;
            }
            audioExport_->stopDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            root_->releaseComputerMidiKeys();
            if (root_->stopSamplePreview)
                root_->stopSamplePreview();
            if (root_->stopMidiPreview)
                root_->stopMidiPreview();
            root_->setEnabled(false);
            commands_->manager.commandStatusChanged();
            exportPage_->showPreparing("Stopping playback…");
            root_->status.setExportProgress(0);
            exportWindow_->enterModalState(exportWindow_->getPeer() != nullptr);
        } catch (const std::exception &e) {
            finishAudioExport({std::string("The export could not start: ") + e.what(), {}});
        }
    }
    bool renderCompletionReady() const {
        return renderDone_.valid() &&
               renderDone_.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }
    void requestAudioExportCancel() {
        if (!audioExport_ || renderCompletionReady())
            return;
        audioExport_->lease->requestStop();
        if (exportPage_)
            exportPage_->showCancelling();
    }
    void pollBackgroundRender() {
        backgroundRender_.reset();
        if (!root_)
            return;
        if (!audioExport_) {
            backgroundRender_ = render::currentHeavyJobLease();
            if (const auto lease = backgroundRender_.lock()) {
                const auto status = lease->status();
                const auto message = status.label + " · " + renderStage(status);
                root_->status.setTrackRenderProgress(juce::String::fromUTF8(message.c_str()), !status.cancelling);
                return;
            }
        }
        root_->status.setTrackRenderProgress({}, false);
    }
    void pollAudioExport() {
        if (!audioExport_ || !audioExport_->documentLocked)
            return;
        if (render_.joinable()) {
            if (renderCompletionReady()) {
                finishSettledAudioExport();
                return;
            }
            const auto status = audioExport_->lease->status();
            if (!status.cancelling && (status.phase != render::HeavyJobPhase::rendering || status.fraction < 0.0))
                exportPage_->showPreparing(renderStage(status));
            return;
        }
        if (audioExport_->lease->stopToken().stop_requested()) {
            finishAudioExport({"The export was cancelled.", {}});
            return;
        }
        if (!document_->exportReady()) {
            if (std::chrono::steady_clock::now() >= audioExport_->stopDeadline)
                finishAudioExport({"Playback did not stop. Try exporting again.", {}});
            return;
        }
        try {
            exportPage_->showPreparing("Preparing the export…");
            if (!document_->captureExportState()) {
                finishAudioExport({document_->error(), {}});
                return;
            }
            if (audioExport_->lease->stopToken().stop_requested()) {
                finishAudioExport({"The export was cancelled.", {}});
                return;
            }
            const auto current = document_->view().current();
            if (!current || !current->tempo)
                throw std::runtime_error("the export has no project tempo");
            const auto &output = audioExport_->output;
            auto jobs = exportJobs(audioExport_->choices, document_->store().path(), output, *current->tempo);
            if (jobs.empty())
                throw std::runtime_error("no tracks were selected");
            exportPreferences_.rememberFolder(*settings_, output.parent_path());
            startRender(std::move(jobs));
        } catch (const std::exception &e) {
            finishAudioExport({std::string("The export could not start: ") + e.what(), {}});
        }
    }
    static bool moveConfirmedExportReplacement(const std::filesystem::path &path,
                                                const media::FileRevision &expected, std::stop_token stop,
                                                const std::function<bool()> &moveToTrash) {
        std::error_code error;
        return !stop.stop_requested() && media::readFileRevision(path, error) == expected &&
               !stop.stop_requested() && moveToTrash();
    }
    void startRender(std::vector<render::Job> jobs) {
        // The transport has stopped and plug-in state has been captured. Each
        // file in the batch uses that same read-only copy of the song.
        auto pinned = render::PinnedProject::capture(document_->store());
        if (!pinned)
            throw std::runtime_error("the project could not be captured");
        std::vector<std::int64_t> playing;
        auto &session = document_->session();
        for (std::size_t i = 0; i < session.entryCount(); ++i) {
            const auto &entry = session.entryAt(i);
            if (!entry.placeholder && !entry.retired && !entry.parked)
                playing.push_back(entry.deviceId);
        }
        for (auto &job : jobs) {
            job.playingDevices = playing;
            session.copyRenderSettingsTo(job.session);
        }
        audioExport_->rendering = true;
        auto stateWarning = document_->pluginStateWarning();
        auto alive = renderAlive_;
        auto lease = audioExport_->lease;
        if (!stateWarning.empty()) {
            root_->say(stateWarning);
            exportPage_->showWarning(stateWarning);
        }
        auto host = std::make_shared<render::HostDispatch>();
        renderHost_ = host;
        render::Control control;
        control.stop = lease->stopToken();
        control.heavyJob = lease;
        control.pinnedProject = pinned;
        control.shownNames = shownTrackNames(root_->reader());
        control.onHost = [host](std::function<void()> action) {
            host->invoke(std::move(action), [host] {
                juce::MessageManager::callAsync([host] { (void)host->service(); });
            });
        };
        control.onWarning = [this, alive, owner = control.onHost](const std::string &message) {
            owner([this, alive, &message] {
                if (!alive->load())
                    return;
                if (exportPage_)
                    exportPage_->showWarning(message);
                if (root_)
                    root_->say(message);
            });
        };
        control.wavProgress = [this, alive, active = std::weak_ptr(lease), count = jobs.size(), lastPercent = 0]
                              (render::JobId id, double current) mutable {
            const double fraction = (static_cast<double>(id - 1) + current) / static_cast<double>(count);
            const auto percent = static_cast<int>(fraction * 100);
            if (percent <= lastPercent)
                return;
            lastPercent = percent;
            juce::MessageManager::callAsync([this, alive, active, fraction] {
                if (!alive->load() || !audioExport_ || audioExport_->lease != active.lock() ||
                    audioExport_->lease->stopToken().stop_requested())
                    return;
                if (exportPage_)
                    exportPage_->showProgress(fraction);
                if (root_)
                    root_->status.setExportProgress(static_cast<int>(std::clamp(fraction, 0.0, 1.0) * 100));
            });
        };
        auto made = holdingOff(loader_.fn(), projectPlugins_.holdOff, {});
        auto renderAudio = [jobs = std::move(jobs), stateWarning = std::move(stateWarning),
                            made = std::move(made), control, stop = lease->stopToken(),
                            folder = audioExport_->output.parent_path(), target = audioExport_->target,
                            listFile = audioExport_->choices.batch.advanced && audioExport_->choices.batch.listFile,
                            song = document_->store().path(),
                            songName = media::pathUtf8(document_->store().path().stem())]() mutable {
            std::unique_ptr<ExportDestinationTransaction> delivery;
            try {
                delivery = std::make_unique<ExportDestinationTransaction>(folder);
                delivery->prepare(jobs, target, [&control](const std::filesystem::path &path,
                                                         const media::FileRevision &expected) {
                    bool moved = false;
                    control.onHost([&] {
                        moved = moveConfirmedExportReplacement(path, expected, control.stop, [&] {
                            return juce::File(juce::String::fromUTF8(media::pathUtf8(path).c_str())).moveToTrash();
                        });
                    });
                    return moved;
                }, stop);
                render::Queue queue;
                for (auto &job : jobs)
                    queue.add(std::move(job));
                queue.run(std::move(made), std::move(control));
                auto entries = queue.snapshot();
                std::set<std::string> warnings;
                for (const auto &entry : entries)
                    warnings.insert(entry.result.warnings.begin(), entry.result.warnings.end());
                const bool complete = std::all_of(entries.begin(), entries.end(), [](const render::Entry &entry) {
                    return entry.result.state == render::JobState::Completed;
                });
                const auto deliveryWarning = complete ? delivery->publish(entries, stop) : delivery->rollback();
                stateWarning = withWarning(std::move(stateWarning), deliveryWarning);
                if (!complete) {
                    for (auto &entry : entries)
                        entry.result.output.clear(); // staged files were not delivered
                }
                auto completion = exportCompletion(entries, stop.stop_requested());
                for (const auto &warning : warnings)
                    stateWarning = withWarning(std::move(stateWarning), warning);
                // Done says what only the delivery knows; the page showed the rest as it came.
                completion.warning = deliveryWarning;
                completion.message = withWarning(std::move(completion.message), stateWarning);
                if (complete) {
                    std::error_code cleanup;
                    if (!delivery->commit(stop, &cleanup))
                        throw std::runtime_error("The export was cancelled.");
                    if (cleanup) {
                        try {
                            completion.message += " Temporary export files could not be removed.";
                        } catch (...) {}
                    }
                    if (listFile) {
                        // Sheet 2: the list of what was exported, beside the files, once their delivery is settled.
                        // Nothing it throws reaches the rollback below: the files are delivered by now.
                        std::string listError;
                        try {
                            if (writeExportList(folder, songName, exportListText(entries, queue.lastRun(), song), listError).empty() &&
                                listError.empty())
                                listError = "The list of what was exported could not be written.";
                        } catch (const std::exception &e) {
                            listError = std::string("The list of what was exported could not be written: ") + e.what();
                        } catch (...) {
                            listError = "The list of what was exported could not be written.";
                        }
                        if (!listError.empty()) {
                            try {
                                completion.warning = withWarning(std::move(completion.warning), listError);
                                completion.message = withWarning(std::move(completion.message), listError);
                            } catch (...) {
                            }
                        }
                    }
                }
                return completion;
            } catch (const std::exception &e) {
                if (delivery) {
                    const auto rollbackWarning = delivery->rollback();
                    stateWarning = withWarning(std::move(stateWarning), rollbackWarning);
                }
                const auto message = stop.stop_requested()
                                         ? "The export was cancelled."
                                         : "The export failed: " + std::string(e.what());
                return ExportCompletion{withWarning(message, stateWarning), {}};
            }
        };
        std::packaged_task<ExportCompletion()> producer(std::move(renderAudio));
        renderDone_ = producer.get_future();
        render_ = std::thread(std::move(producer));
    }
    void finishSettledAudioExport() {
        ExportCompletion completion;
        try {
            completion = renderDone_.get();
        } catch (const std::exception &e) {
            completion.message = "The export failed: " + std::string(e.what());
        } catch (...) {
            completion.message = "The export failed while delivering audio.";
        }
        finishAudioExport(std::move(completion));
    }
    void finishAudioExport(ExportCompletion completion) {
        if (render_.joinable())
            render_.join();
        renderHost_.reset();
        renderDone_ = {};
        bool cancelled = false, rendered = false;
        if (audioExport_) {
            cancelled = completion.output.empty() && audioExport_->lease->stopToken().stop_requested();
            rendered = audioExport_->rendering;
            if (audioExport_->documentLocked) {
                document_->endExport();
                exportWindow_->exitModalState(0);
            }
            // A cancelled export closes the page, as Live's; a written file is shown on it (sheet 1, Done).
            if (cancelled)
                exportWindow_->setVisible(false);
            if (audioExport_->documentLocked) {
                root_->setEnabled(true);
                commands_->manager.commandStatusChanged();
            }
            audioExport_.reset();
        }
        exportInterruption_.settled();
        exportInterruptionPrompt_.close();
        if (exportPage_) {
            if (!completion.output.empty())
                exportPage_->showWritten(completion);
            else if (!cancelled && rendered)
                exportPage_->showDone(completion.message);
            else if (!cancelled)
                exportPage_->showProblem(completion.message); // nothing ran: the page as it was set up
        }
        if (root_)
            root_->status.finishExport(std::move(completion.message), std::move(completion.output));
        if (auto proceed = std::exchange(afterAudioExport_, {}))
            proceed();
    }
    void stopRender() {
        requestAudioExportCancel();
        afterAudioExport_ = {};
        exportInterruption_.settled();
        exportInterruptionPrompt_.close();
        renderAlive_->store(false);
        if (render_.joinable()) {
            renderHost_->wait(renderDone_);
            finishSettledAudioExport();
        } else if (audioExport_) {
            finishAudioExport({"The export was cancelled.", {}});
        }
        renderAlive_ = std::make_shared<std::atomic<bool>>(true);
    }
    void confirmExportInterruption(const juce::String &action, std::function<void()> proceed) {
        const std::weak_ptr<render::HeavyJobLease> interrupted = audioExport_ ? audioExport_->lease : nullptr;
        const bool cancelling = audioExport_ && audioExport_->lease->stopToken().stop_requested();
        if (!exportInterruption_.request(audioExport_.has_value(), cancelling,
                                         [this, interrupted, proceed = std::move(proceed)]() mutable {
                if (audioExport_ && audioExport_->lease == interrupted.lock()) {
                    afterAudioExport_ = std::move(proceed);
                    requestAudioExportCancel();
                } else {
                    exportInterruption_.settled();
                    proceed();
                }
            }))
            return;
        const auto options = juce::MessageBoxOptions()
                                 .withIconType(juce::MessageBoxIconType::WarningIcon)
                                 .withTitle("Export in progress")
                                 .withMessage(action + " will cancel the audio export.")
                                 .withButton(juce::MessageBoxButtonOptions("Keep Exporting", 0)
                                                 .withRole(juce::MessageBoxButtonRole::cancel)
                                                 .withPreferredAction())
                                 .withButton(juce::MessageBoxButtonOptions("Cancel Export and Continue", 1)
                                                 .withRole(juce::MessageBoxButtonRole::destroy))
                                 .withAssociatedComponent(exportWindow_.get());
        exportInterruptionPrompt_ = juce::AlertWindow::showScopedAsync(options, [this, interrupted](int answer) {
            if (juce::JUCEApplicationBase::getInstance() == this && audioExport_ && audioExport_->lease == interrupted.lock())
                exportInterruption_.answer(answer == 1);
        });
    }
    // The plug-in catalogue's service (DF-W34): engine-win's discovery jobs (N58), started, read and
    // adopted on the message thread; the loader runs each on its own worker. Never in a smoke run.
    void startPluginCatalogue() {
        catalogue_ = std::make_unique<PluginCatalogueService>(discoveryPort());
        catalogue_->onChange = [this] {
            if (startupScanJob_ != 0 && catalogue_) {
                if (catalogue_->job() != startupScanJob_) {
                    startupScanJob_ = 0;
                    projectPlugins_.guard->started();
                } else if (const auto &scan = catalogue_->state(); !scan.current.empty()) {
                    projectPlugins_.guard->progress(scan.format + " " + scan.current);
                }
            }
            if (catalogue_ && settingsWindow_)
                settingsWindow_->panel().setPluginScanning(catalogue_->running()); // SC-651
            if (!root_ || !catalogue_)
                return;
            const auto &state = catalogue_->state();
            root_->browser.setPluginScan(state);
            if (appControl_) appControl_->setCataloguePlugins(state);
            // SC-330: the scan's progress stands in the Status Bar while it runs, wherever the Browser is,
            // unless another message holds it; at its end the line goes, or says what went wrong.
            const auto &shown = root_->error();
            const auto *scanShown = &shown;
            std::string withoutOpening;
            const auto job = catalogue_->job();
            if (startupScanNotice_) {
                auto &startup = *startupScanNotice_;
                if (startup.job == 0)
                    startup.job = job;
                // ScanStatusLine compares its own text to the displayed line, even with the opening notice attached.
                const auto size = startup.opening.size();
                if (shown.starts_with(startup.opening) && shown.size() > size && shown[size] == ' ') {
                    withoutOpening = shown.substr(size + 1);
                    scanShown = &withoutOpening;
                }
            }
            const bool anotherScan = startupScanNotice_ && job != 0 && job != startupScanNotice_->job;
            if (auto line = scanLine_.next(state, *scanShown))
                root_->say(startupScanNotice_ && !anotherScan ? withWarning(startupScanNotice_->opening, *line)
                                                              : std::move(*line));
            // The catalogue can start a queued manual scan before sending a Done update.
            if (startupScanNotice_ && startupScanNotice_->job != 0 && job != startupScanNotice_->job)
                startupScanNotice_.reset();
        };
    }
    // The loader's job API (N58) in the service's words.
    DiscoveryPort discoveryPort() {
        DiscoveryPort p;
        p.start = [this](DiscoveryMode mode) {
            const auto admission = loader_.startDiscovery(mode == DiscoveryMode::Refresh       ? device::DiscoveryMode::Refresh
                                                          : mode == DiscoveryMode::Incremental ? device::DiscoveryMode::Incremental
                                                                                               : device::DiscoveryMode::CacheOnly);
            DiscoveryAdmission out;
            if (admission.status == device::DiscoveryStart::Started) {
                out.job = admission.job;
                return out;
            }
            const auto why = admission.error.empty() ? std::string("no reason given") : admission.error;
            out.refusal = admission.status == device::DiscoveryStart::Unavailable
                              ? "the plug-in scanner could not run (" + why + ")"
                              : "the plug-in scan could not start (" + why + ")";
            return out;
        };
        p.progress = [this] {
            const auto progress = loader_.discoveryProgress();
            DiscoveryProgressRead seen{progress.job, progress.hasCandidateTotal, progress.completed, progress.total};
            if (!progress.current.empty()) { // SC-651: the file probed now, named in the Status Bar
                seen.format = progress.phase == device::DiscoveryPhase::Clap ? "CLAP" : "VST3";
                seen.name = progress.current;
            }
            return seen;
        };
        p.adopt = [this](std::uint64_t job) -> std::optional<DiscoveryEnd> {
            const auto result = loader_.adoptDiscovery(job);
            if (!result)
                return std::nullopt;
            using O = device::DiscoveryOutcome;
            using E = DiscoveryEnd::Outcome;
            DiscoveryEnd end;
            switch (result->outcome) {
            case O::Published: end.outcome = E::Published; break;
            case O::Missing: end.outcome = E::Missing; break;
            case O::Legacy: end.outcome = E::Legacy; break;
            case O::Failed: end.outcome = E::Failed; break;
            case O::Cancelled: end.outcome = E::Cancelled; break;
            case O::Stale: end.outcome = E::Stale; break;
            }
            end.report = result->report;
            end.error = result->error;
            return end;
        };
        p.cancel = [this](std::uint64_t job) { return loader_.cancelDiscovery(job); };
        p.listing = [this] { return listingOf(loader_.catalogue().get()); };
        return p;
    }
    // The Browser's list from the loader's catalogue: each VST3 with its kind from the catalogue's
    // instrument flag (N58), named as the loader names it (`device::identityOf`), and each CLAP from its
    // descriptor.
    static PluginListing listingOf(const device::DiscoveryCatalogue *catalogue) {
        PluginListing out;
        if (catalogue == nullptr)
            return out;
        for (const auto &d : catalogue->vst3) {
            const auto id = device::identityOf(d);
            out.plugins.push_back({"vst3", id.uid, id.name, id.vendor, id.version, d.fileOrIdentifier.toStdString(),
                                   d.isInstrument ? PluginEntry::Kind::Instrument : PluginEntry::Kind::Effect});
        }
        for (const auto &c : catalogue->clap)
            out.plugins.push_back({"clap", c.id, c.name, c.vendor, c.version, c.bundlePath, clapKind(c.isInstrument, c.features)});
        return out;
    }
    // The Settings changed: the loader takes the plug-in folders they name (a running discovery is left
    // stale and runs again); when they differ from before, an Incremental discovery searches them.
    void pluginSourcesChanged() {
        configurePluginSources();
        const auto key = pluginSourcesKey();
        if (key == pluginSourcesKey_)
            return;
        pluginSourcesKey_ = key;
        discover(DiscoveryMode::Incremental);
    }
    // The folders the Settings name for both formats, as one string to compare.
    std::string pluginSourcesKey() const {
        std::string error;
        const auto paths = device::pluginSearchPathsFromSettings(*settings_, loader_.defaultSearchPaths(),
                                                                 juce::File::getCurrentWorkingDirectory(), error);
        if (!paths)
            return "error: " + error;
        auto key = paths->vst3.toString().toStdString();
        for (const auto &c : paths->clap)
            key += '\n' + c;
        return key;
    }
    // SC-330 and SC-415: open against the current catalogue and yield between device loads.
    // Discovery may finish during those turns and wake newly available placeholders after install.
    void requestProjectBackup() {
        const auto now = backup::Schedule::Clock::now();
        // A backup is known by its stamp, not by its folder's name: a song kept in a folder named "Backup"
        // (an external drive's, say) is backed up like any other.
        const bool enabled = (!testLaunch() || probeBackups_) && document_ && !document_->store().readOnly() && root_ &&
            !root_->needsFirstSave && !backup::isBackup(document_->store());
        backupSchedule_.arm(now, enabled);
        backupScheduleSource_ = enabled ? appliedSource(document_->store()) : AppliedSource{};
        if (enabled)
            queueProjectBackup(now);
    }
    void queueProjectBackup(backup::Schedule::Clock::time_point now) {
        if (!document_ || !backupScheduleSource_.sameConnection(appliedSource(document_->store()))) {
            backupSchedule_.arm(now, false);
            return;
        }
        auto &store = document_->store();
        try {
            const auto revision = backup::revisionOf(store.db());
            if (!backupSchedule_.claim(now, revision))
                return;
            const auto path = store.path();
            const auto pending = std::ranges::find(pendingProjectBackups_, path, &BackupRequest::project);
            BackupRequest request{path, backupScheduleSource_, revision};
            if (pending == pendingProjectBackups_.end())
                pendingProjectBackups_.push_back(std::move(request));
            else
                *pending = std::move(request);
        } catch (const SQLite::Exception &error) {
            backupSchedule_.arm(now + backup::Schedule::interval, true);
            if (root_) root_->say(std::string("Project backup could not start. ") + error.what());
        }
    }
    // Stop a running timed backup for the user's own job and wait until it
    // has let go of the project file (it stops between copy steps). Its
    // request is queued again when pollProjectBackups reads the result.
    void yieldProjectBackup() {
        if (!backupJob_.valid())
            return;
        if (const auto lease = backupLease_.lock())
            lease->giveWay();
        backupJob_.wait();
    }
    void pollProjectBackups() {
        using namespace std::chrono_literals;
        // Keep listed backups available while a person chooses one or recovery opens it.
        if (backupPrompt_ || chooser_ || presetChooser_ || restoreJob_.valid() || audioExport_)
            return;
        if (backupJob_.valid() && backupJob_.wait_for(0ms) == std::future_status::ready) {
            const auto backup = backupJob_.get();
            if (backup.yielded) {
                // The user's own job took the slot. Back up once it is free,
                // unless a newer request for this song is already waiting.
                if (std::ranges::find(pendingProjectBackups_, backup.request.project, &BackupRequest::project) ==
                    pendingProjectBackups_.end())
                    pendingProjectBackups_.insert(pendingProjectBackups_.begin(), backup.request);
                return;
            }
            auto status = backup.outcome.warning;
            if (!backup.outcome.ok)
                status = "Project backup could not be saved. " + backup.outcome.error;
            for (const auto &obsolete : backup.obsolete) {
                if (adi::backup::trashExpiredBackup(obsolete))
                    continue;
                if (!status.empty()) status += ' ';
                status += "An old project backup could not be moved to the Recycle Bin.";
                break;
            }
            if (document_ && backup.request.source.sameConnection(appliedSource(document_->store()))) {
                if (backup.outcome.ok && backup.outcome.warning.empty())
                    backupSchedule_.recordSuccess(backup.request.revision);
                if (!status.empty() && root_)
                    root_->say(status);
            }
        }
        if (projectOpen_ || projectSave_ || installingDocument_ || quitAfterExport_ ||
            (document_ && (document_->recording() || document_->landingTake())))
            return;
        const auto now = backup::Schedule::Clock::now();
        if (backupSchedule_.due(now))
            queueProjectBackup(now);
        if (backupJob_.valid() || pendingProjectBackups_.empty())
            return;
        // A backup waits for a free slot and gives it up to Freeze, Bounce,
        // Export or any other job; it runs again when that job is done.
        auto lease = render::tryStartYieldingHeavyJob("Project backup");
        if (!lease)
            return;
        auto request = std::move(pendingProjectBackups_.front());
        pendingProjectBackups_.erase(pendingProjectBackups_.begin());
        const auto created = juce::Time::currentTimeMillis() * 1000;
        const auto shutdown = backupStop_.get_token();
        try {
            backup::Job prepared;
            if (document_ && request.source.sameConnection(appliedSource(document_->store())) &&
                !document_->store().synchronizedLocation()) {
                const auto pinned = backup::prepare(document_->store(), created, prepared);
                if (!pinned.ok) {
                    if (root_) root_->say("Project backup could not be saved. " + pinned.error);
                    return;
                }
            }
            backupLease_ = lease;
            backupJob_ = std::async(std::launch::async, [request = std::move(request), prepared = std::move(prepared),
                                                         created, shutdown, admitted = std::move(lease)]() mutable {
                // Give the slot back as soon as the work ends, not when the result is read.
                const auto job = std::move(admitted);
                const std::stop_callback cancel(shutdown, [&] { job->requestStop(); });
                const auto stop = job->stopToken();
                const auto yielded = [&](const StoreFileResult &written) {
                    // Stopped for the user's own job, not cancelled by the user or by quitting.
                    return !written.ok && job->gaveWay() && !shutdown.stop_requested();
                };
                job->setStage(render::HeavyJobPhase::rendering);
                if (!prepared.path.empty()) {
                    auto result = backup::write(prepared, stop);
                    const bool gaveWay = yielded(result.file);
                    return BackupJobResult{std::move(request), std::move(result.file), std::move(result.expired),
                                           gaveWay};
                }
                std::filesystem::path writtenPath;
                auto outcome = Store::writeProjectBackup(request.project, created, stop, &writtenPath);
                std::vector<ProjectBackup> obsolete;
                if (outcome.ok && outcome.warning.empty() && !stop.stop_requested()) {
                    try {
                        obsolete = backup::expiredBackups(request.project, writtenPath);
                    } catch (const std::exception &error) {
                        outcome.warning = "Could not check backup retention. " + std::string(error.what());
                    }
                }
                const bool gaveWay = yielded(outcome);
                return BackupJobResult{std::move(request), std::move(outcome), std::move(obsolete), gaveWay};
            });
        } catch (const std::system_error &error) {
            if (root_) root_->say(std::string("Project backup could not start. ") + error.what());
        }
    }
    bool chooseProjectBackup(const std::filesystem::path &project, const std::string &openError = {}) {
        if (project.empty() || testLaunch() || restoreJob_.valid())
            return false;
        if (backupPrompt_) {
            backupPrompt_->toFront(true);
            return true;
        }
        const auto backups = Store::projectBackups(project);
        if (backups.empty()) return false;
        juce::StringArray names;
        for (const auto &backup : backups)
            names.add(juce::String(media::pathUtf8(backup.path.filename())));
        auto *prompt = new juce::AlertWindow("Open Project Backup",
            openError.empty() ? juce::String("Choose a backup to open as a recovered project.") :
                                juce::String(openError + "\nChoose a backup to recover the project."),
            openError.empty() ? juce::MessageBoxIconType::NoIcon : juce::MessageBoxIconType::WarningIcon,
            window_.get());
        backupPrompt_ = prompt;
        prompt->addComboBox("backup", names, "Backup");
        prompt->getComboBoxComponent("backup")->setSelectedItemIndex(0);
        prompt->addButton("Open Backup", 1, juce::KeyPress(juce::KeyPress::returnKey));
        if (openError.empty())
            prompt->addButton("Choose File...", 2);
        prompt->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        const auto generation = installGeneration_;
        prompt->enterModalState(true, juce::ModalCallbackFunction::create([this, dialog = backupPrompt_, backups, project, generation](int chosen) {
            if (!dialog || generation != installGeneration_ || installingDocument_ || projectOpen_ ||
                quitPending())
                return;
            if (chosen == 2) {
                juce::MessageManager::callAsync([this, generation] {
                    if (juce::JUCEApplicationBase::getInstance() == this && generation == installGeneration_)
                        browseProjectBackup();
                });
                return;
            }
            if (chosen != 1) {
                quitAfterFailedOpen();
                return;
            }
            const auto index = dialog->getComboBoxComponent("backup")->getSelectedItemIndex();
            if (index < 0 || static_cast<std::size_t>(index) >= backups.size()) {
                quitAfterFailedOpen();
                return;
            }
            const auto backup = backups[static_cast<std::size_t>(index)].path;
            const auto songFolder = juce::File(juce::String(media::pathUtf8(project.parent_path())));
            const auto fallback = songFolder.hasWriteAccess() ? std::filesystem::path{} :
                pathFromUtf8(projectsFolder(*settings_).getFullPathName().toStdString());
            const auto stop = backupStop_.get_token();
            try {
                restoreJob_ = std::async(std::launch::async, [project, backup, fallback, stop, generation] {
                    std::filesystem::path recovered;
                    auto result = Store::restoreProjectBackup(project, backup, recovered, stop, fallback);
                    return RestoreJobResult{std::move(recovered), std::move(result), generation};
                });
            } catch (const std::system_error &error) {
                report(std::string("Project recovery could not start. ") + error.what());
                quitAfterFailedOpen();
            }
        }), true);
        return true;
    }
    bool browseProjectBackup() {
        if (testLaunch() || chooser_ || presetChooser_ || projectOpen_ || projectSave_ || installingDocument_ ||
            quitPending() || restoreJob_.valid())
            return false;
        auto start = projectsFolder(*settings_);
        if (document_ && root_ && !root_->needsFirstSave) {
            const auto adjacent = fileFromPath(backup::directoryFor(document_->store().path()));
            if (adjacent.isDirectory()) start = adjacent;
        }
        chooser_ = std::make_unique<juce::FileChooser>("Open ADI backup", start, "*.adi");
        const auto generation = installGeneration_;
        const int flags = juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::openMode;
        chooser_->launchAsync(flags, [this, generation](const juce::FileChooser &picker) {
            const auto chosen = picker.getResult();
            if (chosen != juce::File{} && generation == installGeneration_ && !projectOpen_ && !projectSave_) {
                auto folder = chosen.getParentDirectory();
                if (folder.getFileName() == "Backup") folder = folder.getParentDirectory();
                if (!folder.hasWriteAccess()) folder = projectsFolder(*settings_);
                const auto destination = folder.getNonexistentChildFile("Recovered Project", ".adi", false);
                const auto source = pathFromUtf8(chosen.getFullPathName().toStdString());
                const auto target = pathFromUtf8(destination.getFullPathName().toStdString());
                const auto stop = backupStop_.get_token();
                try {
                    restoreJob_ = std::async(std::launch::async, [source, target, stop, generation] {
                        return RestoreJobResult{target, backup::recover(source, target, stop), generation};
                    });
                } catch (const std::system_error &error) {
                    report(std::string("Project recovery could not start. ") + error.what());
                }
            }
            juce::MessageManager::callAsync([this] {
                if (juce::JUCEApplicationBase::getInstance() == this)
                    chooser_.reset();
            });
        });
        return true;
    }
    void pollProjectRecovery() {
        using namespace std::chrono_literals;
        if (!restoreJob_.valid() || restoreJob_.wait_for(0ms) != std::future_status::ready)
            return;
        auto restored = restoreJob_.get();
        if (!restored.outcome.ok) {
            report("Project backup could not be opened. " + restored.outcome.error);
            quitAfterFailedOpen();
            return;
        }
        if (!restored.outcome.warning.empty() && root_)
            root_->say(restored.outcome.warning);
        if (restored.generation == installGeneration_ && !projectOpen_ && !projectSave_)
            openProject(juce::File(juce::String(media::pathUtf8(restored.path))), false);
    }
    void quitAfterFailedOpen() {
        if (!document_) {
            // SC-173: a launch that has no song yet keeps running and offers its choices again.
            if (!startupChoices_.empty()) {
                offerStartupChoices(startupChoices_);
                return;
            }
            setApplicationReturnValue(1);
            stopTimer();
            quit();
        }
    }

    void openStartupProject(const juce::File &project) {
        if (project != juce::File{}) {
            openProject(project, false);
            return;
        }
        const auto startup = startupSong(*settings_, commands_->recentProjects().getFile(0));
        if (!startup.create) {
            openProject(juce::File(juce::String::fromUTF8(media::pathUtf8(startup.source).c_str())), false);
            return;
        }
        // Open the default Untitled song directly when there is no requested or recovered project.
        std::string failure;
        if (!installNew(nextUntitledProject(*settings_), startup.source, &failure)) {
            if (testLaunch()) {
                report(failure);
                setApplicationReturnValue(1);
                quit();
                return;
            }
            // SC-173: a full disk or a projects folder that cannot be written does not end the launch
            // behind an alert that may never show. ADI stays, says what is wrong, and lets the user
            // open a project or choose another folder.
            offerStartupChoices(failure);
            return;
        }
        startupChoices_.clear();
        startAfterFirstOpen();
    }
    bool quitPending() const noexcept {
        return closing_ || quitPosted_ || quitAfterExport_ || pluginStateQuit_.pending();
    }
    bool startupChoiceActive() const noexcept {
        return startupChoicesAllowed(document_ != nullptr, projectOpen_.has_value(),
                                     installingDocument_, closing_, quitPosted_);
    }
    void dismissStartupPrompts(bool onlyIfModal) {
        dismissModalPrompt(backupPrompt_, onlyIfModal);
        dismissModalPrompt(recordingRecoveryPrompt_, onlyIfModal);
        dismissModalPrompt(startupPrompt_, onlyIfModal);
    }
    void dismissDocumentPrompts(bool onlyIfModal) {
        dismissStartupPrompts(onlyIfModal);
        dismissModalPrompt(snapshotPrompt_, onlyIfModal);
        dismissModalPrompt(presetPrompt_, onlyIfModal);
        dismissModalPrompt(heldOffPrompt_, onlyIfModal);
    }
    // SC-173: the launch has no song: none could be made in the projects folder. The message says why;
    // the user opens a project they have, chooses another projects folder for the new song, or quits.
    void offerStartupChoices(const std::string &message) {
        if (!startupChoiceActive() || startupPrompt_ != nullptr || chooser_ || presetChooser_)
            return;
        startupChoices_ = message;
        auto *prompt = new juce::AlertWindow("ADI", juce::String::fromUTF8(message.c_str()), juce::MessageBoxIconType::WarningIcon);
        startupPrompt_ = prompt;
        prompt->addButton("Open Project...", 1, juce::KeyPress(juce::KeyPress::returnKey));
        prompt->addButton("Choose Folder...", 2);
        prompt->addButton("Quit", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        prompt->enterModalState(true, juce::ModalCallbackFunction::create([this](int answer) {
            juce::MessageManager::callAsync([this, answer] {
                if (juce::JUCEApplicationBase::getInstance() != this || !startupChoiceActive())
                    return;
                if (answer == 1)
                    chooseStartupProject(false);
                else if (answer == 2)
                    chooseStartupProject(true);
                else {
                    startupChoices_.clear();
                    // The user chose to quit: no song was being opened, so the next launch must not
                    // read the launch marker installNew() left as an interrupted open (SC-173 review).
                    projectPlugins_.guard->started(true);
                    setApplicationReturnValue(1);
                    stopTimer();
                    quit();
                }
            });
        }), true);
    }
    void chooseStartupProject(bool folder) {
        const auto start = projectsFolder(*settings_);
        chooser_ = folder ? std::make_unique<juce::FileChooser>("Choose a Folder for New Projects", start)
                          : std::make_unique<juce::FileChooser>("Open ADI Project", start, "*.adi");
        const int flags = juce::FileBrowserComponent::openMode |
                          (folder ? juce::FileBrowserComponent::canSelectDirectories
                                  : juce::FileBrowserComponent::canSelectFiles);
        chooser_->launchAsync(flags, [this, folder](const juce::FileChooser &picker) {
            const auto chosen = picker.getResult();
            juce::MessageManager::callAsync([this, folder, chosen] {
                if (juce::JUCEApplicationBase::getInstance() != this)
                    return;
                chooser_.reset();
                if (!startupChoiceActive())
                    return;
                if (chosen == juce::File{}) {
                    offerStartupChoices(startupChoices_);
                    return;
                }
                if (!folder) {
                    openProject(chosen, false);
                    return;
                }
                std::string why;
                if (!settings_->set("files.projectsFolder", chosen.getFullPathName().toStdString(),
                                    {settings::Actor::User, {}, juce::Time::currentTimeMillis() * 1000}, why) ||
                    !settings_->save(why)) {
                    offerStartupChoices("ADI could not keep the folder you chose. " + why);
                    return;
                }
                openStartupProject({});
            });
        });
    }
    void pollInterruptedRecordings() {
        using namespace std::chrono_literals;
        if (!interruptedRecordings_.valid() || interruptedRecordings_.wait_for(0ms) != std::future_status::ready)
            return;
        std::vector<InterruptedTake> takes;
        try {
            takes = interruptedRecordings_.get();
        } catch (const std::exception &failure) {
            if (diagnosticLog_) diagnosticLog_->write("Recording recovery check failed", failure.what());
        }
        if (document_ || projectOpen_ || quitAfterExport_)
            return;
        if (takes.empty()) {
            openStartupProject(startupProject_);
            return;
        }
        juce::StringArray names;
        for (const auto &take : takes) {
            const auto label = take.projectName.empty() ? media::pathUtf8(pathFromUtf8(take.sourceProject).filename()) : take.projectName;
            const auto item = take.trackNames.empty() ? label : label + " \xc2\xb7 " + take.trackNames;
            names.add(juce::String::fromUTF8(item.c_str()));
        }
        auto *prompt = new juce::AlertWindow("Recover Interrupted Recording",
            "ADI found a recording that was not added to its project. Choose a take to recover and open its project.",
            juce::MessageBoxIconType::WarningIcon);
        recordingRecoveryPrompt_ = prompt;
        prompt->addComboBox("take", names, "Recording");
        prompt->getComboBoxComponent("take")->setSelectedItemIndex(0);
        prompt->addButton("Recover and Open", 1, juce::KeyPress(juce::KeyPress::returnKey));
        prompt->addButton("Not Now", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        prompt->enterModalState(true, juce::ModalCallbackFunction::create([this, dialog = recordingRecoveryPrompt_, takes = std::move(takes)](int answer) mutable {
            if (!dialog || installingDocument_ || document_ || projectOpen_ || quitAfterExport_)
                return;
            const auto index = dialog->getComboBoxComponent("take")->getSelectedItemIndex();
            if (answer != 1 || index < 0 || static_cast<std::size_t>(index) >= takes.size()) {
                openStartupProject(startupProject_);
                return;
            }
            startupTake_ = std::move(takes[static_cast<std::size_t>(index)]);
            openStartupProject(juce::File(juce::String(startupTake_->sourceProject)));
        }), true);
    }

    void openProject(const juce::File &file, bool create, bool alreadyRaised = false) {
        if (pluginStateQuit_.pending())
            return;
        if (document_ && !quitAfterExport_ && !projectSave_ && !projectOpen_ && !installingDocument_ &&
            ProjectDocument::isAlreadyOpen(document_->store().path(), document_->store().readOnly(),
                                           projectPlugins_.holdOff->scope != PluginHoldOff::Scope::None,
                                           pathFromUtf8(file.getFullPathName().toStdString()), create)) {
            if (window_ && !alreadyRaised && !testLaunch()) {
                if (window_->isMinimised())
                    window_->setMinimised(false);
                window_->toFront(true);
                if (auto *modal = juce::Component::getCurrentlyModalComponent())
                    modal->toFront(true);
            }
            return;
        }
        confirmExportInterruption(create ? "Creating a new project" : "Opening another project",
                                  [this, file, create] { beginProjectOpen(file, create); });
    }
    void beginProjectOpen(const juce::File &file, bool create) {
        if (quitAfterExport_ || pluginStateQuit_.pending())
            return;
        if (projectSave_) {
            if (root_)
                root_->say("The project is still being saved.");
            return;
        }
        if (floating_ && floating_->changingWindows()) {
            // New may install synchronously. Retry on the next ordinary timer turn.
            if (!deferredOpen_)
                deferredOpen_ = [this, file, create, generation = installGeneration_] {
                    if (generation == installGeneration_)
                        openProject(file, create);
                };
            return;
        }
        if (projectOpen_ || installingDocument_) {
            if (root_)
                root_->say("Another project is already opening.");
            return;
        }
        dismissStartupPrompts(true);
        if (create) {
            const auto source = file == juce::File{} ? settings_->get("files.startTemplate").get<std::string>()
                                                     : file.getFullPathName().toStdString();
            (void)installNew(nextUntitledProject(*settings_), media::pathFromUtf8(source));
            return;
        }
        try {
            auto &open = projectOpen_.emplace(PendingProjectOpen{});
            open.file = file;
            open.path = pathFromUtf8(file.getFullPathName().toStdString());
            if (projectPlugins_.guard->starting()) open.plugins.guard = projectPlugins_.guard;
            if (!document_)
                open.plugins.guard->step("song", file.getFileName().toStdString());
            if (!testLaunch()) {
                openProgress_ = std::make_unique<ProjectProgressWindow>("Open ADI Project", file, window_.get());
                openProgress_->showStage(juce::String::fromUTF8(openReadingProjectLabel().c_str()));
            }
            std::string catalogueError;
            (void)loader_.hydrateCatalogue(catalogueError);
            if (auto marker = LoadingGuard::read(open.plugins.guard->file(), open.path)) {
                open.crashed = std::move(marker);
                open.plugins.holdOff->scope = PluginHoldOff::Scope::All;
            }
            open.job = ProjectDocument::startOpen(
                open.path, false, holdingOff(loader_.fn(), open.plugins.holdOff, open.plugins.guard), nullptr, {},
                commands_->automationArmed());
        } catch (const std::exception &error) {
            openFailed(error.what());
        }
    }
    bool openWasCancelled() const noexcept { return openProgress_ && openProgress_->cancelled(); }
    void clearProjectOpen() {
        openProgress_.reset();
        projectOpen_.reset();
    }
    void openFailed(std::string error) {
        const auto failed = projectOpen_ ? projectOpen_->path : std::filesystem::path{};
        startupTake_.reset();
        clearProjectOpen();
        // SC-165: a launch whose song cannot be opened (a damaged file named on the command line) stays
        // and says why, with the launch's choices, instead of quitting behind an alert that may not show.
        if (!document_ && !testLaunch())
            startupChoices_ = "ADI could not open “" + media::pathUtf8(failed.filename()) + "”. " + error +
                              "\n\nOpen a project you already have, or choose another folder for new projects.";
        if (!chooseProjectBackup(failed, error)) {
            if (!document_ && !testLaunch()) {
                offerStartupChoices(startupChoices_);
                return;
            }
            if (!document_ && !failed.empty())
                error = "ADI could not open “" + media::pathUtf8(failed.filename()) + "”. " + error;
            report(error);
            quitAfterFailedOpen();
        }
    }
    void openCancelled() {
        clearProjectOpen();
        if (root_)
            root_->say("Project open cancelled.");
        if (!document_ && !startupChoices_.empty()) {
            offerStartupChoices(startupChoices_);
            return;
        }
        if (!document_) {
            stopTimer();
            quit();
        }
    }
    void advanceProjectOpen() {
        if (!projectOpen_)
            return;
        if (openWasCancelled()) {
            openCancelled();
            return;
        }
        auto &job = projectOpen_->job;
        if (!job)
            return;
        using Phase = ProjectDocument::OpenJob::Phase;
        try {
            auto &open = *projectOpen_;
            auto *guard = job->phase() == Phase::loadingDevices && !open.crashed ? open.plugins.guard.get() : nullptr;
            const ScopedLoadingMarker marker(guard, open.path);
            job->advance();
        } catch (const std::exception& error) {
            if (!quitAfterExport_) openFailed(error.what());
            return;
        }
        // A plug-in can run a nested message loop while loading. Handle a
        // quit or cancellation once the host call has returned.
        if (quitAfterExport_)
            return;
        if (openWasCancelled()) {
            openCancelled();
            return;
        }
        switch (job->phase()) {
        case Phase::preparing:
            break;
        case Phase::loadingDevices:
            if (openProgress_) {
                const auto complete = job->completedDevices(), total = job->totalDevices();
                openProgress_->showStage(juce::String::fromUTF8(openLoadingDevicesLabel(complete, total).c_str()),
                                         total ? static_cast<double>(complete) / static_cast<double>(total) : -1.0);
            }
            break;
        case Phase::buildingGraph:
            if (openProgress_)
                openProgress_->showStage(juce::String::fromUTF8(openBuildingGraphLabel().c_str()));
            break;
        case Phase::failed:
            openFailed(job->error());
            break;
        case Phase::ready: {
            const auto file = projectOpen_->file;
            auto next = job->takeDocument();
            if (!next) {
                openFailed("The loaded project was unavailable.");
                return;
            }
            const bool first = !document_;
            auto plugins = projectOpen_->plugins;
            auto crashed = std::move(projectOpen_->crashed);
            if (crashed) {
                plugins.guard->disarm();
                if (first) startupNotice_.clear(); // the held-off prompt gives this warning
            }
            clearProjectOpen();
            if (!install(file, false, std::move(next), std::move(plugins)))
                return;
            if (crashed) {
                LoadingGuard::clear(projectPlugins_.guard->file(), document_->store().path());
                askHeldOff(*crashed);
            }
            std::optional<std::string> recoveryNotice;
            if (auto take = std::exchange(startupTake_, {})) {
                const bool started = document_->startTakeRecovery(*take);
                startupRecoveryPending_ = started;
                if (!started)
                    clearUnadoptedUntitled();
                std::string message = started ? "Recovering the interrupted recording…" : document_->error();
                if (document_->store().upgradedFromMinor()) {
                    // Startup services and a fast recovery can both publish before the first paint.
                    const auto &opening = root_->error();
                    recoveryNotice = withWarning(opening, message);
                    if (started)
                        startupTakeOpeningNotice_ = opening;
                } else {
                    root_->say(std::move(message));
                }
            }
            requestProjectBackup();
            if (first)
                startAfterFirstOpen();
            if (recoveryNotice)
                root_->say(std::move(*recoveryNotice));
            break;
        }
        }
    }
    // A discovery asked for (Rescan, a folder change, the Browser's scan, the startup's): once it has been
    // adopted, a device the open kept as a placeholder whose plug-in is now installed wakes in its place,
    // its stored state restored, without reopening the project (SC-318).
    void discover(DiscoveryMode mode) {
        if (!catalogue_)
            return;
        catalogue_->request(mode);
        discoverAfter();
    }
    // Once the discovery asked for has been adopted: the placeholders whose plug-ins it found wake (SC-318).
    void discoverAfter() {
        if (catalogue_)
            catalogue_->settleThen([this] { discoverWakePending_ = true; });
    }
    void wakeDiscoveredPlugins() {
        // A scan can finish between device loads. Wait for the project that will own the result.
        if (!discoverWakePending_ || !document_ || projectOpen_ || installingDocument_ || quitAfterExport_ || audioExport_)
            return;
        discoverWakePending_ = false;
        const juce::ScopedValueSetter<bool> installing(installingDocument_, true);
        const auto &path = document_->store().path();
        auto *guard = projectPlugins_.guard.get();
        // This launch writes its own marker even if another song is waiting for recovery.
        const ScopedLoadingMarker marker(guard, path);
        if (const auto woke = document_->wakeMissingPlugins(); woke != 0 && root_)
            root_->say(woke == 1 ? std::string("A missing plug-in is installed now and loaded in its place.")
                                 : std::to_string(woke) + " missing plug-ins are installed now and loaded in their places.");
    }
    void stopPluginCatalogue() {
        if (catalogue_)
            catalogue_->stop();
        catalogue_.reset();
    }
    void stopLibrary() {
        if (!libraryThread_.joinable())
            return;
        bool scanning;
        {
            std::lock_guard lock(libraryOwner_->mutex);
            libraryOwner_->stop = true;
            libraryOwner_->cancel.request_stop();
            scanning = libraryOwner_->scanning;
        }
        libraryOwner_->wake.notify_all();
        // A filesystem request may be blocked in the OS even after cancellation.
        if (scanning)
            libraryThread_.detach();
        else
            libraryThread_.join();
    }
    void shutdown() override {
        closeWarning_.close();
        if (!closing_) {
            const auto warning = finishShutdown();
            if (!warning.empty()) {
                if (diagnosticLog_) diagnosticLog_->write("Alert", warning);
                std::fprintf(stderr, "ADI: %s\n", warning.c_str());
            }
        }
        commands_.reset();
        settings_.reset();
    }
    std::string finishShutdown() {
        closing_ = true;
        installingDocument_ = true;
        ++installGeneration_; // invalidate outstanding document callbacks before any window can pump
        // A cancelled open or a normal Quit during discovery is not an interrupted launch.
        if (getApplicationReturnValue() == 0) projectPlugins_.guard->started(true);
        stopTimer();
        appControl_.reset();
        clearProjectOpen();
        stopProjectSave();
        backupStop_.request_stop();
        if (backupJob_.valid()) backupJob_.wait();
        if (restoreJob_.valid()) restoreJob_.wait();
        dismissStartupPrompts(false);
        // The normal Quit path waits in the message loop. Keep ownership here
        // if the platform shuts the application down directly.
        if (export_.joinable())
            export_.join();
        finishQuitExportProbe();
        stopImport();
        exportInterruption_.settled();
        exportInterruptionPrompt_.close();
        pluginStateQuit_.answer(false);
        pluginStateQuitPrompt_.close();
        stopRender();
        closeExport();
        stopLibrary();
        stopPluginCatalogue();
        midiPorts_.reset();
        chooser_.reset();
        chooserHistory_.reset();
        presetChooser_.reset();
        replaceProjectPrompt_.reset();
        settingsWindow_.reset();
        if (exportStopPrompt_) delete exportStopPrompt_.getComponent();
        if (snapshotPrompt_ != nullptr)
            delete snapshotPrompt_.getComponent();
        if (presetPrompt_ != nullptr)
            delete presetPrompt_.getComponent();
        dismissModalPrompt(heldOffPrompt_, false);
        manager_.removeChangeListener(this);
        detachAudio();
        waitColorCabEdit();
        // A take still recording or landing goes into its project before the project closes (MX-09).
        const bool takeSettled = !document_ || document_->settleRecording(); // Quit: nothing is left to tell
        mainMeterSource_.reset();
        floating_.reset();
        historyWindow_.reset();
        if (window_)
            window_->place.flush(); // a move still settling is kept (WIN-02)
        releaseWindow(window_, root_); // root_ is null before the window's teardown can pump (A27)
        return closeProject(takeSettled, false);
    }
    void completeQuit() {
        if (closing_) return;
        // Let the command or prompt that requested Quit unwind first.
        if (quitPosted_) return;
        quitPosted_ = true;
        juce::MessageManager::callAsync([this] {
            if (juce::JUCEApplicationBase::getInstance() != this || closing_) return;
            const auto warning = finishShutdown();
            if (warning.empty() || testLaunch() || headlessProbe()) {
                if (!warning.empty()) std::fprintf(stderr, "ADI: %s\n", warning.c_str());
                quit();
                return;
            }
            if (diagnosticLog_) diagnosticLog_->write("Alert", warning);
            const auto options = juce::MessageBoxOptions()
                                     .withIconType(juce::MessageBoxIconType::WarningIcon)
                                     .withTitle("ADI")
                                     .withMessage(juce::String::fromUTF8(warning.c_str()))
                                     .withButton(juce::MessageBoxButtonOptions("OK", 0)
                                                     .withRole(juce::MessageBoxButtonRole::cancel)
                                                     .withPreferredAction());
            closeWarning_ = juce::AlertWindow::showScopedAsync(options, [](int) {
                juce::JUCEApplicationBase::quit();
            });
        });
    }
    // Every edit is already in the file (ADR-0203 d13). Keep the window
    // responsive while an archive finishes before quitting.
    void systemRequestedQuit() override {
        if (closing_ || quitPosted_) return;
        if (projectSave_) {
            quitAfterProjectSave_ = true;
            return;
        }
        if (reloadingHistory_) {
            quitAfterHistoryReload_ = true;
            return;
        }
        if (quitAfterExport_ || pluginStateQuit_.pending())
            return;
        if (root_ && !root_->commitInfoText())
            return;
        confirmExportInterruption("Quitting ADI", [this] { finishQuit(); });
    }
    void finishQuit() {
        // An export can defer quitting while the editor is still available.
        if (root_ && !root_->commitInfoText())
            return;
        if (export_.joinable()) {
            quitAfterExport_ = true;
            showExportQuitProgress();
            return;
        }
        const auto warning = pluginStateQuit_.request([this]() -> std::optional<std::string> {
            if (!document_)
                return std::string{};
            if (document_->capturePluginState())
                return document_->pluginStateWarning();
            report(document_->error());
            return std::nullopt;
        }, [this] { completeQuit(); });
        if (!warning)
            return;
        const auto options = juce::MessageBoxOptions()
                                 .withIconType(juce::MessageBoxIconType::WarningIcon)
                                 .withTitle("Quit ADI?")
                                 .withMessage(juce::String::fromUTF8(warning->c_str()))
                                 .withButton(juce::MessageBoxButtonOptions("Stay", 0)
                                                 .withRole(juce::MessageBoxButtonRole::cancel)
                                                 .withPreferredAction())
                                 .withButton(juce::MessageBoxButtonOptions("Quit with Stored State", 1)
                                                 .withRole(juce::MessageBoxButtonRole::destroy))
                                 .withAssociatedComponent(window_.get());
        pluginStateQuitPrompt_ = juce::AlertWindow::showScopedAsync(options, [this](int answer) {
            if (juce::JUCEApplicationBase::getInstance() == this && pluginStateQuit_.answer(answer == 1))
                completeQuit();
        });
    }
    void anotherInstanceStarted(const juce::String &commandLine) override {
        // A test launch runs on its own (WTS-01); should one reach here, it opens nothing.
        if (quitPending() || testLaunch())
            return;
        const auto project = forwardedLaunch(commandLine, juce::File::getCurrentWorkingDirectory(),
            {window_.get(), settingsWindow_.get(), openProgress_.get(), saveProgress_.get(), exportWindow_.get(),
             recordingRecoveryPrompt_.getComponent(), startupPrompt_.getComponent(), backupPrompt_.getComponent(),
             exportStopPrompt_.getComponent(), snapshotPrompt_.getComponent(), presetPrompt_.getComponent(),
             juce::Component::getCurrentlyModalComponent()});
        if (project != juce::File{})
            openProject(project, false, true);
    }

  private:
    void configurePluginSources() {
        std::string error;
        if(!device::configurePluginSearchPaths(loader_,*settings_,error))report(error);
    }
    void refreshDiagnosticLog() {
        if (diagnosticLog_ && diagnosticLog_->refresh(*settings_) && document_)
            diagnosticLog_->write("Open project", media::pathUtf8(document_->store().path().filename()));
    }
    void refreshCacheLimits() {
        const auto limits = audio::limitsFromSettings({
            {audio::kCacheMaxSizeKey, settings_->get(audio::kCacheMaxSizeKey)},
            {audio::kCacheMinFreeKey, settings_->get(audio::kCacheMinFreeKey)},
        });
        if (limits.maxBytes == cacheLimits_.maxBytes && limits.minFreeBytes == cacheLimits_.minFreeBytes)
            return;
        audio::defaultDecodeCache().setLimits(limits);
        cacheLimits_ = limits;
    }
    void refreshTestTone() {
        if (live_)
            live_->testTone.set(settingsWindow_ && settingsWindow_->panel().testTone(),
                                settings_->get("audio.testToneVolumeDb").get<float>(),
                                settings_->get("audio.testToneFrequencyHz").get<int>());
    }
    void report(const std::string &text) {
        if (diagnosticLog_)
            diagnosticLog_->write("Alert", text);
        // A test launch reports to stderr, never in a window (WTS-01).
        if (testLaunch()) {
            std::fprintf(stderr, "ADI: %s\n", text.c_str());
            return;
        }
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "ADI",
                                               juce::String(text));
    }
    void reopenBackgroundAudioForPlayback() {
        if (!bridge_ || !settings_ || !backgroundAudio_.released)
            return;
        const auto error = backgroundAudio_.reopenForPlayback(manager_, *settings_, juce::Process::isForegroundProcess());
        if (!backgroundAudio_.released && error.isEmpty())
            applyInputChannels();
        if (error.isNotEmpty() && root_)
            root_->status.setAudioDeviceProblem("Could not reopen the audio device: " + error);
    }
    void pollBackgroundAudio() {
        if (!bridge_ || !settings_ ||
            (!backgroundAudio_.released && !settings_->stored().contains("audio.releaseDeviceInBackground")))
            return;
        const bool foreground = juce::Process::isForegroundProcess();
        if (foreground && !backgroundAudio_.released)
            return;
        const auto preview = samplePreview_.status().phase;
        using Phase = engine::SamplePreview::Phase;
        const bool playing = preview == Phase::Loading || preview == Phase::Playing ||
                             (document_ && (document_->mailbox().desiredPlaying() || document_->mailbox().playing() ||
                                            document_->recording() || document_->landingTake()));
        const bool wasReleased = backgroundAudio_.released;
        const auto error = backgroundAudio_.update(manager_, *settings_, foreground, playing);
        if (backgroundAudio_.released && !wasReleased)
            bridge_->acknowledgeDeviceSetup(); // an intentional stop, no device-loss warning
        if (wasReleased && !backgroundAudio_.released && error.isEmpty())
            applyInputChannels();
        if (error.isNotEmpty() && root_)
            root_->status.setAudioDeviceProblem("Could not reopen the audio device: " + error);
    }
    void detachAudio() {
        backgroundAudio_ = {};
        userDeviceChoice_.reset();
        returnedDeviceGuard_.clear();
        if (bridge_)
            manager_.removeAudioCallback(bridge_.get());
        manager_.closeAudioDevice();
        bridge_.reset();
        live_.reset();
        if (document_)
            document_->stopDetachedTransport();
    }
    void auditionSample(std::filesystem::path path, double fraction) {
        if (audioExport_)
            return;
        if (!document_ && !bridge_ && !noAudio_ && !audioEngineOff_)
            attachAudio();
        if (!noAudio_) {
            reopenBackgroundAudioForPlayback();
            const auto why = audioPlaybackProblem(manager_.getCurrentAudioDevice(), audioEngineOff_, true);
            if (!why.empty()) {
                if (root_)
                    root_->say(why);
                return;
            }
        }
        previewError_.clear();
        samplePreview_.play(std::move(path), fraction);
    }
    void refreshSamplePreview() {
        const auto preview = samplePreview_.status();
        const auto *selected = root_->browser.selectedSample();
        std::shared_ptr<const BrowserPanel::PreviewPeaks> peaks;
        if (selected && preview.waveform && selected->path == preview.waveform->path)
            peaks = std::shared_ptr<const BrowserPanel::PreviewPeaks>(preview.waveform, &preview.waveform->bins);
        const bool matches = selected && selected->path == preview.playingPath;
        using Phase = engine::SamplePreview::Phase;
        root_->browser.setPreviewDisplay(std::move(peaks),
                                        matches && preview.phase == Phase::Playing
                                            ? std::optional<double>{preview.position} : std::nullopt,
                                        matches && preview.phase == Phase::Finished);
        if (!preview.error.empty() && preview.error != previewError_) {
            previewError_ = preview.error;
            root_->say(previewError_);
        }
    }
    void clearUnadoptedUntitled() {
        if (!document_ || !root_ || !root_->needsFirstSave || document_->canRetireUntitled())
            return;
        untitledIdentity_.reset();
        untitledFolder_.clear();
        root_->needsFirstSave = false;
        if (!testLaunch()) {
            commands_->rememberProject(
                juce::File(juce::String::fromUTF8(media::pathUtf8(document_->store().path()).c_str())));
            if (window_ && window_->menu())
                window_->menu()->menuItemsChanged();
        }
        commands_->manager.commandStatusChanged();
        requestProjectBackup();
    }
    std::string closeProject(bool takeSettled, bool alert = true) {
        startupRecoveryPending_ = false;
        if (!document_)
            return {};
        const auto path = document_->store().path();
        const bool mayDiscard = takeSettled && document_->mayDiscardUntitled();
        const auto warning = ProjectDocument::close(std::move(document_));
        if (untitledIdentity_) {
            finishClosingUntitledProject(path, *untitledIdentity_, untitledFolder_, mayDiscard && warning.empty(),
                                         testLaunch() ? nullptr : commands_.get());
            untitledIdentity_.reset();
            untitledFolder_.clear();
        }
        if (alert && !warning.empty()) report(warning);
        return warning;
    }
    // `failure`, when given, receives the plain words of a failure instead of an alert (SC-173).
    bool installNew(const juce::File &file, const std::filesystem::path &templatePath = {},
                    std::string *failure = nullptr) {
        if (!document_) projectPlugins_.guard->step("song", file.getFileName().toStdString());
        if (file == juce::File{}) {
            const auto words = untitledFolderProblem(projectsFolder(*settings_));
            if (failure)
                *failure = words;
            else
                report(words);
            return false;
        }
        std::string error;
        std::string catalogueError;
        (void)loader_.hydrateCatalogue(catalogueError); // no scanner child or root enumeration
        const auto projectPath = pathFromUtf8(file.getFullPathName().toStdString());
        ProjectPluginLoad plugins;
        if (projectPlugins_.guard->starting()) plugins.guard = projectPlugins_.guard;
        if (!document_ && !templatePath.empty()) plugins.guard->progress(media::pathUtf8(templatePath.filename()));
        const juce::ScopedValueSetter<bool> installing(installingDocument_, true);
        std::unique_ptr<ProjectDocument> next;
        {
            const ScopedLoadingMarker marker(plugins.guard.get(), projectPath);
            next = ProjectDocument::open(projectPath, true,
                                         holdingOff(loader_.fn(), plugins.holdOff, plugins.guard), error,
                                         &commands_->recordingDefaults(), templatePath, commands_->automationArmed());
        }
        if (!next) {
            if (diagnosticLog_)
                diagnosticLog_->write("Project creation failed", file.getFileName().toStdString());
            if (failure) {
                *failure = untitledFolderProblem(file.getParentDirectory().getParentDirectory(), error);
                std::error_code ignored;
                if (std::filesystem::is_empty(projectPath.parent_path(), ignored))
                    std::filesystem::remove(projectPath.parent_path(), ignored);
                return false;
            }
            if (!document_) error = "ADI could not create “" + file.getFileName().toStdString() + "”. " + error;
            report(error);
            return false;
        }
        const bool installed = install(file, true, std::move(next), std::move(plugins));
        if (installed && !error.empty() && root_)
            root_->say(withWarning(root_->error(), error));
        if (!installed) {
            std::error_code ignored;
            if (std::filesystem::is_empty(projectPath.parent_path(), ignored))
                std::filesystem::remove(projectPath.parent_path(), ignored);
        }
        return installed;
    }
    bool install(const juce::File &file, bool create, std::unique_ptr<ProjectDocument> next,
                 ProjectPluginLoad plugins, bool afterHistoryReload = false) {
        const juce::ScopedValueSetter<bool> installing(installingDocument_, true);
        // Loading a backup or another project may have taken long enough for another edit.
        const bool infoRefused = !afterHistoryReload && root_ && !root_->commitInfoText();
        if (infoRefused || (document_ && !afterHistoryReload && !document_->requirePluginState())) {
            if (!infoRefused)
                report(document_->error());
            if (create) {
                const auto path = next->store().path();
                std::error_code ignored;
                const auto identity = media::readFileIdentity(path, ignored);
                next.reset();
                if (identity)
                    (void)discardUntouchedProject(path, *identity);
            }
            return false;
        }
        if (appControl_) appControl_->attach(nullptr);
        // A worker preparing for the document going is stopped; its result is dropped.
        ++installGeneration_;
        hotSwap_.reset();
        dismissDocumentPrompts(true);
        replaceProjectPrompt_.reset();
        importStop_.request_stop();
        juce::PopupMenu::dismissAllActiveMenus();
        // An export of the old project stops, and its page goes: its tracks and range were that project's.
        stopRender();
        closeExport();
        exportPreferences_.forgetTrack();
        // Detach callbacks BEFORE their processor, window services or plug-ins die.
        detachAudio();
        samplePreview_.stop();
        samplePreview_.select({});
        // A take still recording or landing goes into the project it was recorded in (MX-09); a take that
        // could not be kept says so before that project goes.
        const bool takeSettled = afterHistoryReload || !document_ || document_->settleRecording();
        if (document_ && !afterHistoryReload) {
            if (!takeSettled)
                report("The last take was still being saved and could not be kept; the new project opened.");
            else if (auto landed = document_->takeLanded(); landed && landed->warns())
                report(landed->message);
        }
        mainMeterSource_.reset();
        floating_.reset();
        historyWindow_.reset();
        // A project opened keeps the main window where it stands, full screen or not (WIN-02).
        std::optional<window_place::Rect> standingAt;
        bool fullScreen = false;
        if (window_) {
            window_->place.flush();
            standingAt = standing(*window_, fullScreen);
        }
        // The timer and posted callbacks read root_; the window's teardown can run them (walk-A A27).
        releaseWindow(window_, root_);
        if (!afterHistoryReload) {
            stopImport();
            waitColorCabEdit();
            yieldProjectBackup();
            const bool reopening = document_ && next && document_->reopeningSameFile(*next);
            if (reopening && !create && !next->adoptWindowHistory(*document_))
                report(next->error());
            closeProject(takeSettled, !reopening);
        }
        document_ = std::move(next);
        startupRecoveryPending_ = false;
        startupTakeOpeningNotice_.clear();
        startupScanNotice_.reset();
        document_->setDailyHistoryClock([] {
            const auto now = juce::Time::getCurrentTime();
            return std::pair<std::int64_t, int>{now.toMilliseconds() * 1000, now.getUTCOffsetSeconds() / 60};
        });
        if (!testLaunch()) document_->enableRecordingRecovery();
        if (appControl_) appControl_->attach(document_.get());
        projectPlugins_ = std::move(plugins);
        document_->devicePresetLibrary = [this] { return userLibraryPath(); };
        document_->copyImportedMedia = [this] { return importChoicesFrom(*settings_).copyIn; };
        document_->resolvePresetPlugin = [this](const preset::Identity &identity, bool midi) {
            return installedPresetDevice(identity, midi);
        };
        // SC-447. AudioDeviceManager::getXRunCount adds two causes: the driver's own under- and overruns
        // (the device's count, -1 where the driver cannot count) and the callbacks that overran their time
        // (the computer fell behind). Each is reported as what it is.
        document_->deviceDropoutCount = [this] {
            const auto *device = manager_.getCurrentAudioDevice();
            return device ? device->getXRunCount() : -1;
        };
        document_->processingOverrunCount = [this] {
            const auto *device = manager_.getCurrentAudioDevice();
            const int driver = device ? std::max(0, device->getXRunCount()) : 0;
            return std::max(0, manager_.getXRunCount() - driver);
        };
        document_->pluginRouteDefault = [](const std::string &format, const std::string &uid)
            -> std::optional<engine::RouteChoice> {
            std::string why;
            auto registry = PluginRegistry::open(appdata::pluginRegistryFile(), why);
            return registry ? registry->route(format, uid) : std::nullopt;
        };
        const auto unnamed = document_->untitledAtOpen(create, startupTake_ ? &*startupTake_ : nullptr);
        if (create || unnamed) {
            const auto &path = document_->store().path();
            untitledIdentity_ = unnamed;
            // Only an Untitled-specific folder, never the user's chosen projects folder.
            if (create && file.getParentDirectory().getParentDirectory() == projectsFolder(*settings_))
                untitledFolder_ = path.parent_path();
        } else if (!afterHistoryReload && !testLaunch()) {
            commands_->rememberProject(file);
        }
        if (diagnosticLog_)
            diagnosticLog_->write(create ? "Created project" : "Opened project", file.getFileName().toStdString());
        auto root = std::make_unique<AdiRootComponent>(document_->view(), document_->ops(),
                                                       document_->mailbox(), *commands_,
                                                       document_->views(),
                                                       document_->sessionState(), "main");
        root_ = root.get();
        midiFeed_.discardRemote();
        remoteOpenedMs_ = juce::Time::getMillisecondCounterHiRes();
        root->sendComputerMidi = [this](const engine::Event &event) {
            (void)midiFeed_.pushComputerMidi(juce::Time::getMillisecondCounterHiRes(), event);
        };
        root->needsFirstSave = create || unnamed.has_value();
        loadFadePresets();
        root->fadePresets = &fadePresets_;
        root->onFadePresetsChanged = [this] { saveFadePresets(); };
        if (diagnosticLog_)
            root->onStatusMessage = [this](const std::string &message) { diagnosticLog_->write("Status Bar", message); };
        root->attachTrackRendering(*document_);
        root->status.cancelTrackRender.onClick = [this] {
            if (const auto lease = backgroundRender_.lock())
                lease->requestStop();
        };
        document_->configureTrackRenderDispatch([](std::function<void()> action) {
            juce::MessageManager::callAsync(std::move(action));
        });
        document_->configureFreezeTail(settings_->get("devices.freezeTailSeconds").get<double>());
        document_->session().setSamplePreview(&samplePreview_);
        root->selectSamplePreview = [this](std::filesystem::path path) { samplePreview_.select(std::move(path)); };
        root->playSamplePreview = [this](std::filesystem::path path, double fraction) {
            auditionSample(std::move(path), fraction);
        };
        root->stopSamplePreview = [this] {
            samplePreview_.stop();
            previewError_.clear();
        };
        root->browser.setCurrentProjectSnapshot(projectLibrary_.update(document_->store()));
        root->browser.restoreLabel(*settings_);
        root->browser.setLibrarySnapshot(library_, libraryReady_, pendingPlaces_);
        root->browser.requestLibraryRescan = [this] { startLibrary(true); };
        root->browser.editFileTag = [this](const LibraryFile &tagTarget, std::string tag, bool assigned) {
            if (!libraryOwner_ || tagTarget.indexedPath.empty()) {
                root_->say("Choose a file in an indexed folder.");
                return;
            }
            {
                std::lock_guard lock(libraryOwner_->mutex);
                libraryOwner_->tags.push_back({tagTarget.volumeId, tagTarget.indexedPath, std::move(tag), assigned});
            }
            startLibrary(true);
        };
        root->browser.requestAddFolder = [this] { chooseBrowserFolder(); };
        root->browser.addFolders = [this](std::span<const std::filesystem::path> folders) {
            editBrowserFolders(folders, ContentFolderEdit::Add);
        };
        root->browser.removeFolder = [this](const std::filesystem::path &folder) {
            editBrowserFolders(std::span{&folder, 1}, ContentFolderEdit::Remove);
        };
        root->browser.locateFolder = [this](const std::filesystem::path &folder) { chooseBrowserFolder(folder); };
        refreshDevicePresets();
        root->browser.loadDevicePreset = [this](const std::filesystem::path &path) {
            return loadDevicePreset(path);
        };
        root->browser.swapChoice = [this](const BrowserPanel::HotSwapChoice &choice) { return swapBrowserChoice(choice); };
        root->browser.leaveHotSwap = [this] { leaveHotSwap(); };
        root->launchSampleEditor = [asker = juce::Component::SafePointer<AdiRootComponent>(root_)](
                                       const std::filesystem::path &editor, std::int64_t mediaId, bool copy) {
            if (asker == nullptr)
                return false;
            auto &store = asker->editStore();
            const auto project = fileFromPath(store.path());
            const auto folder = media::projectFolder(store);
            Payload identity;
            try {
                identity = media::mediaRow(store.db(), mediaId);
            } catch (const std::exception &e) {
                asker->say(std::string("The sample could not be opened: ") + e.what());
                return true;
            }
            return juce::Thread::launch([asker, project, folder, editor = fileFromPath(editor),
                                         identity = std::move(identity), copy] {
                std::string error;
                const auto source = media::resolveMedia(folder, identity, error);
                juce::ChildProcess process;
                auto message = source.empty() ? "The sample could not be opened: " + error
                                               : launchExternalSampleEditor(process, editor, fileFromPath(source), project, copy);
                if (!message.empty())
                    juce::MessageManager::callAsync([asker, message = std::move(message)] {
                        if (asker != nullptr)
                            asker->say(message);
                    });
#if !JUCE_WINDOWS
                // JUCE reaps a POSIX child when isRunning observes its exit.
                while (process.isRunning())
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
#endif
            });
        };
        root->devices.publication = [this] { return document_->parameterFeed().current(); };
        root->devices.pollParameterEdits = [this] { document_->pollParameterEdits(); };
        root->devices.parameterDemand = [this](const void *consumer, const std::vector<std::int64_t> &ids) {
            document_->setParameterDemand(consumer, ids);
        };
        root->automationParameters = [this](std::int64_t track) { return document_->automationParameters(track); };
        root->sharedAnalysis = document_->analysis();
        const auto meterOwner = juce::Component::SafePointer<AdiRootComponent>(root_);
        root->mixViewPanel.stack.setLimiterObserver([this, meterOwner](const DevicePanelData &target) {
            if (!meterOwner || !document_ || root_ != meterOwner.getComponent())
                return mix::limiter::ReductionMailbox::Lease{};
            return document_->observeLimiterReduction(target.id, target.runtime);
        });
        const auto mainTrack = root->analysisTrack();
        mainMeterSource_ = std::make_shared<MainMeterSource>(MainMeterSource{
            mainTrack, [this, meterOwner, mainTrack]() -> std::optional<MainMeterSnapshot> {
                // The component token expires before this document is destroyed.
                // Views retain only a weak owner callback, never a Session pointer.
                if (!meterOwner || !document_ || root_ != meterOwner.getComponent() ||
                    meterOwner->analysisTrack() != mainTrack) return {};
                return readMainMeterSnapshot(document_->session().mainLoudness(), mainTrack,
                                             document_->session().spec().sampleRate);
            }});
        root->infoSpectrum.setMainMeterSource(mainMeterSource_);
        root->mixViewPanel.mainMeterSource = mainMeterSource_;
        const auto *auditionDocument = document_.get();
        root->mixViewPanel.mainMeter.setAuditionSink([this, meterOwner, auditionDocument](engine::MainAudition mode) {
            if (meterOwner && root_ == meterOwner.getComponent() && document_.get() == auditionDocument)
                document_->session().setMainAudition(mode);
        });
        root->mixViewPanel.analysis.setMainMeterSource(mainMeterSource_);
        root->mixViewPanel.analyzerDock.meters.setMainMeterSource(mainMeterSource_);
        root->devices.functionAvailability = device::mixFunctionAvailability;
        root->devices.addFunction = [this](mix::Function kind, std::int64_t track) {
            const bool ok = document_->addMixFunction(kind, track);
            if (root_) root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.moveFunction = [this](const DevicePanelData &expected, std::int64_t track,
                                           std::optional<std::int64_t> before) {
            const bool ok = document_->moveMixFunction(expected, track, before);
            if (root_) root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->mixerView.extractChain = [this](std::int64_t track, std::int64_t rack, std::int64_t chain, bool mixer) {
            const auto created = document_->extractRackChain(track, rack, chain, mixer, &commands_->recordingDefaults());
            if (!created && root_) root_->say(document_->error());
            return created;
        };
        root->devices.moveDevice = [this](const DevicePanelData &expected, std::int64_t track,
                                         std::optional<std::int64_t> before) {
            const bool ok = document_->moveDevice(expected, track, before);
            if (root_) root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.moveSelection = [this](std::span<const DevicePanelData> selection, std::int64_t track,
                                             std::optional<std::int64_t> before) {
            const bool ok = document_->moveDevices(selection, track, before);
            if (root_) root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.gesture = [this](std::int64_t id, const std::string &param,
                                       engine::ParamEventKind kind, double value) {
            const bool ok = document_->parameterGesture(id, param, kind, value);
            if (root_ && (!ok || kind == engine::ParamEventKind::Begin))
                root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.guardedGesture = [this](std::int64_t id, const std::string &param,
                                             engine::ParamEventKind kind, double value,
                                             const engine::DeviceRuntimeToken &expected, std::uint64_t instance) {
            const bool ok = document_->parameterGestureExpected(id, param, kind, value, expected, instance);
            if (root_ && (!ok || kind == engine::ParamEventKind::Begin)) root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.guardedPairGesture = [this](std::int64_t id, const engine::ParameterPair &values,
            engine::ParameterPairEvent event, const engine::DeviceRuntimeToken &expected, std::uint64_t instance,
            std::shared_ptr<const gesture::OwnerToken> &owner) {
            const bool ok = document_->parameterPairGestureExpected(id, values, event, expected, instance, owner);
            if (root_ && (!ok || event == engine::ParameterPairEvent::Begin))
                root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.targetCurrent = [this](std::int64_t id, const engine::DeviceRuntimeToken &expected,
                                            std::uint64_t instance) {
            return document_->deviceTargetCurrent(id, expected, instance);
        };
        root->devices.parseParameterText = [this](const DevicePanelData &target, const std::string &parameter,
                                                  const std::string &text) {
            if (document_ && document_->deviceTargetCurrent(target.id, target.runtime, target.instance))
                if (const auto *instance = document_->session().instanceFor(target.id))
                    return instance->paramValueFromText(parameter, text);
            return device::ParameterTextValue{};
        };
        root->devices.submit = [this](const std::string &op, Payload p) {
            const bool ok = document_->deviceAction(op, std::move(p));
            if (root_)
                root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.copy = [this](std::int64_t id, bool cut) {
            // Cut keeps the copy only once the device is gone, so a refused Cut leaves the
            // clipboard as it was.
            adi::DeviceCopy copy;
            const bool ok = document_->copyDevice(id, copy) && (!cut || document_->deviceAction("device.remove", {{"id", id}}));
            if (ok) {
                deviceClipboard_.clear();
                deviceClipboard_.push_back(std::move(copy));
            }
            if (root_)
                root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.removeSelection = [this](std::span<const DevicePanelData> selection) {
            const bool ok = document_->removeDevices(selection);
            if (root_) root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.copySelection = [this](std::span<const DevicePanelData> selection, bool cut) {
            const bool ok = document_->copyDevices(selection, deviceClipboard_, cut);
            if (root_) root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.paste = [this](std::int64_t track, std::optional<std::int64_t> before) {
            const bool copied = !deviceClipboard_.empty() &&
                                commands_->latestClipboardSource() == AppCommands::ClipboardSource::Device;
            const bool ok = copied && document_->pasteDevices(deviceClipboard_, track, before);
            if (!ok && root_)
                root_->say(copied ? document_->error() : std::string("Copy a device first."));
            return ok;
        };
        root->devices.duplicate = [this](std::int64_t id, std::int64_t track, std::optional<std::int64_t> before) {
            adi::DeviceCopy copy;
            const bool ok = document_->copyDevice(id, copy) &&
                document_->pasteDevices(std::span(&copy, 1), track, before, ProjectDocument::DevicePaste::Duplicate);
            if (root_)
                root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.duplicateSelection = [this](std::span<const DevicePanelData> selection, std::int64_t track,
                                                  std::optional<std::int64_t> before) {
            std::vector<adi::DeviceCopy> copy;
            const bool ok = document_->copyDevices(selection, copy) &&
                document_->pasteDevices(copy, track, before, ProjectDocument::DevicePaste::Duplicate);
            if (root_) root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.holdsCopy = [this] {
            return !deviceClipboard_.empty() && commands_->latestClipboardSource() == AppCommands::ClipboardSource::Device;
        };
        // SC-325: a plug-in's expression route chosen from its menu is remembered for that plug-in in the
        // application's registry (ADR-0134 d7), the default its next instance starts with.
        root->devices.rememberRoute = [this](const DevicePanelData &target, engine::RouteChoice route) {
            std::string why;
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::system_clock::now().time_since_epoch()).count();
            auto registry = PluginRegistry::open(appdata::pluginRegistryFile(), why);
            if ((!registry || !registry->remember(target.format, target.uid, route, now, why)) && root_)
                root_->say("The choice is kept in this project, not for the plug-in's next instance: " + why);
        };
        // SC-329: a plug-in's own programs and preset files, from its device menu. The plug-in's state change
        // is a capture boundary: the parameter glue records it as one undo step at its next drain.
        const auto pluginOf = [this](const DevicePanelData &target) -> device::DeviceInstance * {
            if (!document_)
                return nullptr;
            auto *instance = document_->session().instanceFor(target.id);
            return instance != nullptr && instance->loaded() ? instance : nullptr;
        };
        root->devices.programsOf = [pluginOf](const DevicePanelData &target) {
            std::pair<std::vector<std::string>, std::int32_t> out{{}, -1};
            if (auto *instance = pluginOf(target)) {
                out.first = instance->programNames();
                out.second = instance->currentProgram();
            }
            return out;
        };
        root->devices.selectProgram = [this, pluginOf](const DevicePanelData &target, std::int32_t index) {
            auto *instance = pluginOf(target);
            const bool ok = instance != nullptr && instance->selectProgram(index);
            if (!ok && root_)
                root_->say("The plug-in did not change its program.");
            return ok;
        };
        root->devices.loadsPresetFiles = [pluginOf](const DevicePanelData &target) {
            auto *instance = pluginOf(target);
            return instance != nullptr && instance->loadsPresetFiles();
        };
        root->devices.loadPresetFile = [this, pluginOf](const DevicePanelData &target) {
            if (chooser_ || presetChooser_ || audioExport_ || !document_ || document_->exporting() ||
                projectOpen_ || projectSave_ || installingDocument_ || quitPending())
                return;
            auto *instance = pluginOf(target);
            if (instance == nullptr)
                return;
            const auto pattern = juce::String::fromUTF8(instance->presetFilePattern().c_str());
            presetChooser_ = std::make_unique<juce::FileChooser>("Load Preset File", juce::File(), pattern);
            const auto installed = installGeneration_;
            presetChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                        [this, target, installed](const juce::FileChooser &chooser) {
                const auto presetFile = chooser.getResult();
                juce::MessageManager::callAsync([this, picker = &chooser] {
                    if (juce::JUCEApplicationBase::getInstance() == this && presetChooser_.get() == picker)
                        presetChooser_.reset();
                });
                auto *presetDocument = document_.get();
                if (presetFile == juce::File() || installGeneration_ != installed || !presetDocument ||
                    audioExport_ || presetDocument->exporting() || projectOpen_ || projectSave_ ||
                    installingDocument_ || quitPending())
                    return;
                const bool targetCurrent = presetDocument->deviceTargetCurrent(target.id, target.runtime, target.instance);
                if (installGeneration_ != installed || document_.get() != presetDocument)
                    return;
                if (!targetCurrent) {
                    if (root_)
                        root_->say("That device changed. Open its menu again.");
                    return;
                }
                auto *plugin = presetDocument->session().resolveDevice(target.runtime);
                std::string why;
                if (plugin == nullptr || !plugin->loaded() ||
                    !plugin->loadPresetFile(presetFile.getFullPathName().toStdString(), why)) {
                    if (root_)
                        root_->say(why.empty() ? std::string("The preset file was not loaded.") : why);
                } else if (root_) {
                    root_->say("Loaded " + presetFile.getFileName().toStdString() + ".");
                }
            });
        };
        root->retainedDeviceId = [this] { return document_->retainedDeviceId(); };
        root->devices.compareDevice = [this](const DevicePanelData &target, DeviceCompare action) {
            const bool ok = document_->compareDevice(target, action);
            if (root_) root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.savePreset = [this](const DevicePanelData &target) { promptDevicePreset(target); };
        root->devices.saveChainPreset = [this](const DevicePanelData &rack, const rows::DeviceChain &chain) {
            promptDevicePreset(rack, chain);
        };
        root->devices.saveDefaultPreset = [this](const DevicePanelData &target) { saveDefaultPreset(target); };
        root->submitNewTrack = [this](std::vector<OpRequest> requests) {
            return document_->submitNewTrack(std::move(requests));
        };
        root->saveTrackDefault = [this](std::int64_t track) {
            const bool saved = document_->saveTrackDefault(track);
            root_->say(saved ? "Saved the default track." : document_->error());
        };
        root->devices.saveSampleDropDefault = [this](const DevicePanelData &target, bool drumRack) {
            const bool saved = document_->saveSampleDropDefault(target, drumRack);
            root_->say(saved ? "Saved the sample drop default." : document_->error());
        };
        root->devices.hotSwap = [this](const DevicePanelData &target, std::optional<std::int32_t> slot) {
            beginHotSwap(target, slot);
        };
        root->devices.keyChoices=[this](const DevicePanelData& target){return document_->deviceKeyChoices(target);};
        root->devices.setKey=[this](const DevicePanelData& target,const DeviceKeyChoice& choice){
            const bool ok=document_->setDeviceKeyChoice(target,choice);
            if(root_)
                root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.setKeyGain=[this](const DevicePanelData& target,double gainDb){
            const bool ok=document_->setDeviceKeyGain(target,gainDb);
            if(root_)
                root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        root->devices.setKeyListen=[this](const DevicePanelData& target,bool listen){
            const bool ok=document_->setDeviceSidechainListen(target,listen);
            if(root_)
                root_->say(ok ? std::string{} : document_->error());
            return ok;
        };
        // A device's sample slot (D5): a file assigned, or the slot cleared; one undo step each.
        root->devices.assignSample = [this](std::int64_t device, std::int32_t slot, const std::string &path) {
            const auto now = std::chrono::duration_cast<std::chrono::microseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
            const auto samplePath = pathFromUtf8(path);
            if (isColorCabDevice(device))
                return startColorCabEdit(device, [&] { return document_->sampleEditJob(device, slot, samplePath, now); });
            const bool ok = document_->assignSample(device, slot, samplePath, now);
            if (!ok && root_)
                root_->say(document_->error());
            return ok;
        };
        root->devices.clearSample = [this](std::int64_t device, std::int32_t slot) {
            const bool ok = document_->clearSample(device, slot);
            if (!ok && root_)
                root_->say(document_->error());
            return ok;
        };
        root->devices.rebuildColorCab = [this](const DevicePanelData &target, dsp::ColorCabOptions options) {
            if (!document_->deviceTargetCurrent(target.id, target.runtime, target.instance))
                return false;
            return startColorCabEdit(target.id, [&] { return document_->colorCabDesignJob(target.id, options); });
        };
        root->devices.colorCabBuilding = [this](std::int64_t device) {
            return colorCabEdit_ && colorCabEdit_->device == device && colorCabEditCurrent(*colorCabEdit_);
        };
        root->loadDrumDevice = [this](const DrumTarget &target, const rows::PluginRef &ref) {
            if (document_->insertDrumDevice(target,ref)) return true;
            if (root_) root_->say(document_->error());
            return false;
        };
        root->loadDrumSamples = [this](std::int64_t track, std::int64_t rack, int key,
                                       std::span<const std::filesystem::path> paths, bool layer) {
            if (document_->loadDrumSamples(track, rack, key, paths, juce::Time::currentTimeMillis()*1000, layer)) return true;
            if (root_) root_->say(document_->error());
            return false;
        };
        root->swapDrumPads = [this](std::int64_t track, std::int64_t rack, int from, int to, bool layer) {
            if (document_->swapDrumPads(track, rack, from, to, layer)) return true;
            if (root_) root_->say(document_->error());
            return false;
        };
        root->loadSampleInstrument = [this](std::int64_t track, const std::filesystem::path &samplePath,
                                            std::string &why) {
            const auto now = juce::Time::currentTimeMillis() * 1000;
            if (document_->loadSampleInstrument(track, samplePath, now))
                return true;
            why = document_->error();
            return false;
        };
        // The Browser's Plug-Ins (DF-W9): the catalogue of the app's one loader, kept by its discovery
        // service (DF-W34, N58); the projects load from the same loader. A smoke run scans nothing.
        if (catalogue_) {
            root->browser.scanPlugins = [this] {
                discover(DiscoveryMode::Incremental);
            };
            root->browser.setPluginScan(catalogue_->state());
            if (appControl_) appControl_->setCataloguePlugins(catalogue_->state());
            scanLine_ = {};
            if (auto line = scanLine_.next(catalogue_->state(), root->error()))
                root->say(std::move(*line));
        }
        // A built-in device from the browser (D4): one undo step, its reason in the Status Bar.
        root->loadBuiltin = [this](const std::string &uid, DeviceLoadTarget destination) {
            const bool ok = document_->insertBuiltin(uid, destination.track, destination.before, &commands_->recordingDefaults(),
                                                     commands_->exclusiveArm(), destination.newInstrumentTrack);
            if (!ok && root_)
                root_->say(document_->error());
            return ok;
        };
        // A VST3 or CLAP plug-in from the browser (DF-W9 on N57): one undo step. The Browser lists the
        // loader's catalogue (N58), so the session makes it from a catalogue hit, which the loader serves
        // while a discovery runs too. Every listed plug-in carries its kind; `kindGuessed` is the
        // fallback for one that does not.
        root->loadPlugin = [this](rows::PluginRef ref, DeviceLoadTarget destination, bool kindGuessed) {
            // A plug-in the project already holds keeps the kind its reference stores.
            std::optional<std::string> stored;
            if (kindGuessed)
                if ((stored = storedSubtype(document_->store(), ref.format, ref.uid)))
                    ref.subtype = *stored;
            const auto newest = [this] {
                return document_->store().db().execAndGet("SELECT COALESCE(MAX(id), 0) FROM devices").getInt64();
            };
            const auto before_ = newest();
            // As Live loads one: an instrument onto a MIDI track only, in place of the track's instrument
            // (walk-A A26).
            if (!document_->loadPlugin(ref, destination.track, destination.before, &commands_->recordingDefaults(),
                                       commands_->exclusiveArm(), destination.newInstrumentTrack)) {
                if (root_)
                    root_->say(document_->error());
                return false;
            }
            if (!root_)
                return true;
            // A plug-in that did not load stays in the chain as a placeholder, bypassed: say so and why.
            const auto made = newest();
            if (const auto *entry = made > before_ ? document_->session().entryFor(made) : nullptr; entry && entry->placeholder) {
                root_->say(ref.name + " did not load (" + entry->error + "); it stays in the chain, bypassed. Undo removes it.");
                return true;
            }
            // Auto-Open Plug-In Windows (WIN-03): its window, once the feed shows it.
            if (made > before_)
                root_->pluginAdded(made);
            const auto kind = ref.subtype == "instrument" ? "an instrument" : ref.subtype == "midi_effect" ? "a MIDI effect" : "an audio effect";
            if (kindGuessed)
                root_->say(stored ? ref.name + " went in as " + kind + ", as this project holds it." :
                                    ref.name + " went in as " + kind + ": its plug-in catalogue does not say its kind.");
            return true;
        };
        // The control bar's Re-Enable Automation and Automation Arm (manual 25.4, 25.1; N26): the
        // session's state, through the document.
        root->reenableAutomation = [this] {
            const bool ok = document_->reenableAutomation();
            if (!ok && root_)
                root_->say(document_->error());
            return ok;
        };
        // Options > Delay Compensation (MX-04): the application's setting, which this project's session
        // follows from its open and at each toggle.
        root->applyDelayCompensation = [this](bool on) {
            // The Settings window's row follows the menu's switch, so its next click is not wasted.
            if (settingsWindow_)
                settingsWindow_->panel().refreshValues();
            if (!document_ || document_->setDelayCompensation(on))
                return true;
            if (root_)
                root_->say(document_->error());
            return false;
        };
        if (!document_->setDelayCompensation(commands_->delayCompensation()))
            root->say(document_->error());
        // Options > Chase MIDI Notes (SC-232): the same, from the open and at each toggle.
        root->applyChaseMidiNotes = [this](bool on) {
            if (settingsWindow_)
                settingsWindow_->panel().refreshValues();
            if (document_)
                document_->setChaseMidiNotes(on);
        };
        document_->setChaseMidiNotes(commands_->chaseMidiNotes());
        document_->setChaseMidiControllers(commands_->chaseMidiControllers());
        document_->setChaseMidiPitchBend(commands_->chaseMidiPitchBend());
        document_->setChaseMidiProgramChange(commands_->chaseMidiProgramChange());
        root->overrideLane = [this](std::int64_t lane) {
            const bool ok = document_->overrideAutomationLane(lane);
            if (!ok && root_)
                root_->say(document_->error());
            return ok;
        };
        root->reenableLane = [this](std::int64_t lane) {
            const bool ok = document_->reenableAutomation(lane);
            if (!ok && root_)
                root_->say(document_->error());
            return ok;
        };
        // The same granted channel map the bridge passes to the engine's Cue bus.
        root->physicalOutputChannels = [this] {
            return bridge_ ? bridge_->configuredOutputs() : std::nullopt;
        };
        root->externalAudioOutputs = [this] { return std::span<const std::pair<int, std::string>>(audioOutputs_); };
        root->monoAudioOutputs = [this] { return std::span<const std::pair<int, std::string>>(monoAudioOutputs_); };
        root->instrumentOutputs = [this](std::int64_t track) {
            std::vector<std::pair<rows::TrackAudioInput, std::string>> result;
            for (auto* node : document_->session().chainFor(track)) {
                for (auto& port : node->instance().additionalOutputs()) {
                    rows::TrackAudioInput input{track, engine::Tap::PluginOutput,
                                                node->processingDeviceId(), port.index};
                    result.emplace_back(input, std::move(port.name));
                }
            }
            return result;
        };
        root->validateAudioRouting = [this](const rows::Model &model, std::string &error) {
            return document_->session().validateRouting(model, error);
        };
        root->midiTrackOutputs = [this] {
            std::vector<MidiPortListing> ports;
            if (midiPorts_)
                for (const auto& port : midiPorts_->ports())
                    if (port.output && port.open && port.switches.track)
                        ports.push_back({port.id, port.name});
            return ports;
        };
        refreshMidiInputPorts(*root);
        root->configureMidiRouting = [this] {
            if (applicationCommand(AppCommands::Settings))
                settingsWindow_->panel().showPage("Tempo & MIDI");
        };
        root->externalAudioInputs = [this] { return document_->externalAudioInputs(); };
        root->externalInputMeter = document_->externalInputMeter();
        document_->setAutomationArmed(commands_->automationArmed());
        root->automationArmed = [this] { return document_->automationArmed(); };
        root->armAutomation = [this](bool armed) {
            document_->setAutomationArmed(armed);
            if (document_->automationArmed() != armed && root_ && !document_->error().empty())
                root_->say(document_->error());
        };
        // Arm, monitoring and Arrangement Record (MX-09): the session's rows, and the recorder.
        root->readRecordStates = [this] { return document_->recordStates(); };
        root->setSelectionArmedTrack = [this](std::int64_t track) { return document_->session().setSelectionArmedTrack(track); };
        root->setTakeLaneAudition = [this](std::int64_t track, std::int64_t lane) {
            return document_->session().auditionTakeLane(document_->store(), track, lane);
        };
        root->setRecordStates(document_->recordStates());
        root->refreshSelectionArming();
        root->previewMidiNote = [this](std::int64_t track, int key, int velocity, bool held) {
            return document_ && document_->session().previewMidiNote(track, key, velocity, held);
        };
        root->stopMidiPreview = [this] {
            if (document_)
                document_->session().stopMidiPreview();
        };
        root->midiKeysSounding = [this](std::int64_t track) {
            return document_ ? document_->session().midiKeysSounding(track) : std::array<std::uint64_t, 2>{};
        };
        root->openAudioSettings = [this] {
            if (applicationCommand(AppCommands::Settings))
                settingsWindow_->panel().showPage("Audio");
        };
        root->audioPlaybackUnavailable = [this]() -> std::string {
            if (noAudio_)
                return {};
            reopenBackgroundAudioForPlayback();
            return audioPlaybackProblem(manager_.getCurrentAudioDevice(), audioEngineOff_, false);
        };
        root->prepareRecordingInput = [this](std::function<void(bool)> complete) {
            return prepareAudioRecording(std::move(complete));
        };
        root->startRecording = [this](std::int64_t insertTick, bool playing, bool overdub) {
            auto *audioDevice = manager_.getCurrentAudioDevice();
            if (audioDevice == nullptr) {
                root_->say("Recording needs an audio device. Choose one in the Settings' Audio page.");
                return false;
            }
            applyInputChannels();
            const int inputs = audioDevice->getActiveInputChannels().countNumberOfSetBits();
            const auto correction = engine::recordingLatencyCorrection(
                device::reportedRoundTripLatency(*audioDevice), audioDevice->getCurrentSampleRate(),
                settings_->get("audio.driverErrorCompensationMs").get<double>());
            const auto recordFolder = settings_->get("files.recordFolder").get<std::string>();
            const auto format = recordingWavFormat(settings_->get("record.bitDepth").get<int>());
            if (!document_->startRecording(insertTick, inputs, playing, correction, recordFolder, format, overdub,
                                           settings_->get("record.importEdgeFades").get<bool>(),
                                           root_->needsFirstSave && document_->canRetireUntitled() ? untitledIdentity_ : std::nullopt)) {
                root_->say(document_->error());
                return false;
            }
            root_->say(playing ? "Recording from the playhead." : "Recording.");
            return true;
        };
        root->stopRecording = [this] {
            document_->stopRecording();
            refreshRecordingPreview();
        };
        root->recording = [this] { return document_->recording(); };
        root->setPhaseNudge = [this](int direction) { return document_ && document_->setPhaseNudge(direction); };
        root->phaseNudge = [this] { return document_ ? document_->phaseNudge() : 0; };
        root->landingRecording = [this] { return document_->landingTake(); };
        root->liveMidiTakes = [this] { return document_->liveMidiTakes(); };
        root->capturingAudioTake = [this] { return document_->capturingAudioTake(); };
        root->captureRecentMidi = [this](std::int64_t tick, bool playing) {
            auto result = document_->captureRecentMidi(tick, playing);
            root_->say(std::move(result.message));
            if (result.ok && !result.clips.empty()) root_->selectClip(result.clips.front());
            root_->transport.capture.setEnabled(document_->canCaptureMidi());
        };
        // Export Audio/Video (EX-11): the Export page, then a file, then a render on a worker.
        root->exportAudio = [this](const ExportChoices &c) { openExport(c); };
        root->promptInsertSilence = [owner = root.get()](AdiRootComponent::InsertSilenceReply reply) {
            auto *prompt = new juce::AlertWindow("Set Time to Insert", "Enter bars, beats and sixteenths.",
                                                 juce::MessageBoxIconType::NoIcon, owner);
            prompt->addTextEditor("length", "0.0.0", "Length");
            prompt->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey));
            prompt->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
            prompt->enterModalState(
                true, juce::ModalCallbackFunction::create(documentPromptReply(owner, prompt,
                    [reply = std::move(reply)](juce::AlertWindow &dialog, int chosen) {
                        if (chosen == 1)
                            reply(dialog.getTextEditorContents("length").toStdString());
                        else
                            reply(std::nullopt);
                    })),
                true);
        };
        // A mixer drag heard while it moves (MX-23, SRF-02): the document's live gesture.
        root->beginMixerDrag = [this](const gesture::RelativeScalarSelection &selection, std::optional<double> value,
                                      const std::string &label) {
            const bool ok = document_->beginMixerDrag(selection, value, label);
            if (!ok)
                root_->say(document_->error());
            return ok;
        };
        root->mixerDrag = [this](double value) { return document_->mixerDrag(value); };
        root->endMixerDrag = [this] {
            const bool ok = document_->endMixerDrag();
            if (!ok)
                root_->say(document_->error());
            return ok;
        };
        root->cancelMixerDrag = [this] { document_->cancelMixerDrag(); };
        root->beginBoundDrag = [this](std::int64_t binding, const gesture::RelativeScalarSelection &selection,
                                      const std::string &label) {
            const bool ok = document_->beginMixerDrag(selection, std::nullopt, label, binding);
            if (!ok)
                root_->say(document_->error());
            return ok;
        };
        root->boundDrag = [this](std::int64_t binding, double value) { return document_->mixerDrag(value, binding); };
        root->endBoundDrag = [this](std::int64_t binding) {
            const bool ok = document_->endMixerDrag(binding);
            if (!ok)
                root_->say(document_->error());
            return ok;
        };
        root->cancelBoundDrag = [this](std::int64_t binding) { document_->cancelMixerDrag(binding); };
        for (auto *panel : {&root->mixer, &root->mixerView}) {
            // The strips' meters: the engine's scalar per strip (UI-ARCHITECTURE §9; N9, #381),
            // through the session; null until the session has a strip for the track. The strips
            // live as long as the session, and the session outlives the root (`document_` is
            // replaced after `window_`, above).
            panel->meter = [this](std::int64_t track) -> const engine::StripMeter * {
                const auto *strip = document_->session().strips().stripFor(track);
                return strip != nullptr ? &strip->meter() : nullptr;
            };
            panel->rackMeter = [this](std::int64_t rack, std::int64_t chain) {
                return document_->session().rackMeter(rack, chain);
            };
            panel->midiActivity = [this](std::int64_t track) {
                const auto *clips = document_->session().midiClips();
                return clips != nullptr ? clips->noteActivity(track) : engine::MidiNoteActivity{};
            };
            panel->autoGain = [this](bool lufs) {
                const bool ok = document_->autoGainStage(lufs);
                if (root_)
                    root_->say(ok ? "Auto Gain Stage done; one undo step." : document_->error());
                return ok;
            };
        }
        // ADI's import with choices (E5): prepared on a worker of its own, against a connection of
        // its own on the project's file; committed back on the message thread, to the same document
        // only, as one undo step (stale when the project moved meanwhile).
        root->importMaterial = [this](const std::vector<std::pair<std::string, std::string>> &files,
                                      std::int64_t track, std::int64_t pos, bool separate,
                                      const ImportChoices &choices, AdiRootComponent::AppendMidi appendMidi,
                                      AdiRootComponent::MaterialDone done) {
            if (importing_ && importing_->load())
                return false;
            const auto now = juce::Time::currentTimeMillis() * 1000;
            ProjectDocument::MaterialBatchJob job;
            try {
                job = document_->materialBatchJob(files, track, pos, separate, choices, commands_->recordingDefaults(), now);
                job.defaultsIndex = appdata::libraryIndexFile();
                job.batch.placementPolicy = edit_plan::capturePolicy(*settings_);
                if (choices.warp) {
                    const auto policy = library::sampleWarpPolicyFromSettings(settings_->stored());
                    for (auto &item : job.batch.imports) item.shortSamplePolicy = policy;
                }
            } catch (const std::exception &error) {
                done(0, 0, error.what());
                return true;
            }
            if (import_.joinable())
                import_.join(); // the last one has finished
            importing_ = std::make_shared<std::atomic<bool>>(true);
            importStop_ = std::stop_source{};
            // The window and the document it asked for, by the install's generation and a safe
            // pointer, never by an address a later document could reuse.
            const auto installed = installGeneration_;
            const auto asker = juce::Component::SafePointer<AdiRootComponent>(root_);
            import_ = std::thread([this, job = std::move(job), finished = std::move(done), installed, asker, appendMidi, running = importing_,
                                   stop = importStop_.get_token()] {
                auto prepared =
                    std::make_shared<adi::clip_edit::MaterialEdit>(ProjectDocument::prepareMaterialBatch(job, stop));
                running->store(false);
                juce::MessageManager::callAsync([this, job, finished, installed, asker, prepared, appendMidi, stop] {
                    if (juce::JUCEApplicationBase::getInstance() != this || installGeneration_ != installed ||
                        asker == nullptr || asker.getComponent() != root_ || !document_)
                        return;
                    const auto landed = document_->landMaterialBatch(*prepared, job, appendMidi,
                                                                     [&asker] { return asker->error(); },
                                                                     stop.stop_requested());
                    if (landed.committed && !document_->synchronise())
                        report(document_->error());
                    finished(landed.clip, landed.track, landed.why);
                });
            });
            return true;
        };
        // SC-377: a plain drop's files read on the import worker (a connection of its own), each
        // file's name said as it is read; Esc stops it. Back on the message thread, to the same document only.
        root->captureAudio = [this](std::vector<std::string> paths, AdiRootComponent::CaptureDone done) {
            if (importing_ && importing_->load())
                return false;
            if (import_.joinable())
                import_.join(); // the last one has finished
            importing_ = std::make_shared<std::atomic<bool>>(true);
            importStop_ = std::stop_source{};
            const auto installed = installGeneration_;
            const auto asker = juce::Component::SafePointer<AdiRootComponent>(root_);
            const auto project = document_->projectPath();
            const auto defaultsIndex = appdata::libraryIndexFile();
            const auto now = juce::Time::currentTimeMillis() * 1000;
            import_ = std::thread([this, paths = std::move(paths), finished = std::move(done), installed, asker,
                                   project, defaultsIndex, now, running = importing_, stop = importStop_.get_token()] {
                std::vector<AdiRootComponent::CapturedFile> captured;
                std::string why;
                std::int64_t nextId = 0;
                for (std::size_t i = 0; i < paths.size() && why.empty(); ++i) {
                    const auto name = pathFromUtf8(paths[i]).filename().u8string();
                    juce::MessageManager::callAsync([this, asker, installed, line = "Reading “" +
                                                         std::string(name.begin(), name.end()) + "”" +
                                                         (paths.size() > 1 ? " (" + std::to_string(i + 1) + " of " +
                                                                                 std::to_string(paths.size()) + ")"
                                                                           : std::string()) +
                                                         "… Esc cancels."] {
                        if (asker != nullptr && asker.getComponent() == root_ && installGeneration_ == installed &&
                            root_->capturing())
                            root_->say(line);
                    });
                    AudioImport one;
                    one.firstFreeId = nextId;
                    std::string bad;
                    if (!ProjectDocument::captureImport(project, paths[i], now, one, bad, stop, defaultsIndex)) {
                        if (stop.stop_requested()) {
                            why = "Cancelled.";
                            break;
                        }
                        captured.push_back({std::nullopt, bad}); // SC-389: named, and the others go on
                        continue;
                    }
                    if (!one.media.opType.empty())
                        nextId = std::max(nextId, one.mediaId + 1);
                    captured.push_back({std::move(one), {}});
                }
                running->store(false);
                juce::MessageManager::callAsync([this, finished, installed, asker, captured = std::move(captured), why] {
                    if (juce::JUCEApplicationBase::getInstance() != this || installGeneration_ != installed ||
                        asker == nullptr || asker.getComponent() != root_ || !document_)
                        return;
                    finished(captured, why);
                });
            });
            return true;
        };
        // The selected interval belongs to the song revision at the key press.
        root->captureCrops = [this](std::vector<AdiRootComponent::CropTarget> targets, AdiRootComponent::CropDone done) {
            if ((importing_ && importing_->load()) || document_->store().readOnly())
                return false;
            std::vector<clip_edit::AudioCropTarget> audioTargets;
            audioTargets.reserve(targets.size());
            for (const auto &target : targets)
                audioTargets.push_back({target.clip, target.range});
            const auto project = document_->projectPath();
            const auto head = OpJournal(document_->store()).headSeq();
            const auto installed = installGeneration_;
            const auto asker = juce::Component::SafePointer<AdiRootComponent>(root_);
            if (import_.joinable())
                import_.join();
            importing_ = std::make_shared<std::atomic<bool>>(true);
            importStop_ = std::stop_source{};
            import_ = std::thread([this, project, audioTargets = std::move(audioTargets), head, installed, asker,
                                   finished = std::move(done), running = importing_, stop = importStop_.get_token()] {
                auto prepared = std::make_shared<clip_edit::MaterialEdit>();
                StoreError openError{};
                if (auto store = Store::open(project, openError, true))
                    *prepared = clip_edit::prepareAudioCrops(*store, audioTargets, stop);
                else
                    prepared->edit.error = "Cannot read the project for Crop.";
                running->store(false);
                juce::MessageManager::callAsync([this, installed, asker, finished, prepared, stop, head] {
                    if (juce::JUCEApplicationBase::getInstance() != this || installGeneration_ != installed ||
                        asker == nullptr || asker.getComponent() != root_ || !document_)
                        return;
                    const auto &expected = prepared->edit.options.expectHead;
                    if (stop.stop_requested() || (prepared->edit.ok && (!expected || *expected != head))) {
                        prepared->edit.ok = false;
                        prepared->edit.error = stop.stop_requested() ? "Crop cancelled." : "The project changed during Crop.";
                    }
                    finished(*prepared);
                });
            });
            return true;
        };
        root->captureCrop = [this](std::int64_t clip, auto range, AdiRootComponent::CropDone done) {
            return root_ && root_->captureCrops &&
                   root_->captureCrops({AdiRootComponent::CropTarget{clip, range}}, std::move(done));
        };
        root->cancelCapture = [this] { importStop_.request_stop(); };
        root->chooseAudioFile = [this](AdiRootComponent::ChosenAudioFile chosen) {
            if (chooser_ || presetChooser_ || !document_ || projectOpen_ || projectSave_ || installingDocument_ ||
                quitPending())
                return false;
            const auto path = media::pathUtf8(document_->store().path());
            const auto folder = juce::File(juce::String::fromUTF8(path.c_str())).getParentDirectory();
            // The same decoder as the drop path recognises files by content.
            chooser_ = std::make_unique<juce::FileChooser>("Import Audio File", folder, "*");
            chooser_->launchAsync(juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::openMode,
                                  [this, chosen = std::move(chosen), generation = installGeneration_](const juce::FileChooser &chooser) {
                                      juce::MessageManager::callAsync([this] {
                                          if (juce::JUCEApplicationBase::getInstance() == this)
                                              chooser_.reset();
                                      });
                                      if (generation == installGeneration_ && !installingDocument_ && !projectOpen_ &&
                                          !projectSave_ && !quitPending())
                                          chosen(chooser.getResult());
                                  });
            return true;
        };
        root->importAudio = [this](const std::string &path, AudioImport &out, std::string &why) {
            // The history's clock: microseconds UTC.
            const auto now = juce::Time::currentTimeMillis() * 1000;
            if (document_->prepareImport(path, now, out, appdata::libraryIndexFile()))
                return true;
            why = document_->error();
            return false;
        };
        root->saveSampleDefaults = [this](std::int64_t clip, std::string &why) {
            if (document_->saveSampleDefaults(clip, appdata::libraryIndexFile()))
                return true;
            why = document_->error();
            return false;
        };
        // Undo and Redo commit the knob edits still held first (DF-W29).
        root->editsHeld = [this] { return document_->hasPendingParameterGestures(); };
        root->pluginEditorStateHeld = [this] { return document_->hasPluginEditorState(); };
        root->copyTrackDevices = [this](Payload &contents, OpTransactionInputs &inputs, std::string &reason) {
            if (document_->copyTrackDevices(contents, inputs)) return true;
            reason = document_->error();
            return false;
        };
        root->beforeDeleteTrack = [this](std::span<const std::int64_t> tracks, std::string &reason) {
            if (document_->requireTrackPluginState(tracks)) return true;
            reason = document_->error();
            return false;
        };
        root->beforeUngroupTrack = [this](std::int64_t track, std::string &reason) {
            const std::array<std::int64_t, 1> removed{track};
            if (document_->requireTrackPluginState(removed, false)) return true;
            reason = document_->error();
            return false;
        };
        root->beforeClipTrackDrop = [this](std::string &reason) {
            if (document_->requirePluginState())
                return true;
            reason = document_->error();
            return false;
        };
        document_->endWindowTurns = [window = juce::Component::SafePointer<AdiRootComponent>(root.get())] {
            if (window) window->settleRemoteMidi();
        };
        root->settleEdits = [this] {
            const bool ok = document_->settleParameters();
            if (!ok && root_)
                root_->say(document_->error());
            return ok;
        };
        root->afterEdit = [this] {
            if (!document_->synchronise())
                report(document_->error());
        };
        root->restoreStoredHistory = [this](HistoryRestoreTarget target) {
            const auto generation = installGeneration_;
            confirmExportInterruption("Restoring a stored project version", [this, generation, target] {
                pendingHistoryReload_ = {generation, target};
            });
            return true;
        };
        // The audio clips' waveforms, from the document's own worker (N40).
        root->arrangement.waveforms = &document_->waveforms();
        root->unavailableClipMedia = [this](std::int64_t clip) {
            const auto *playback = document_->session().clips();
            return playback && playback->mediaUnavailable(clip);
        };
        root->clipPlaybackUnavailable = [this](std::int64_t clip) {
            return document_->session().clipPlaybackUnavailable(clip);
        };
        root->status.setPlaybackProblems(document_->session().problems());
        root->locateClipMedia = [this](std::int64_t clip) { locateMissingSample(clip); };
        root->applicationCommand = [this](int id) { return applicationCommand(id); };
        root->browser.openTemplate = [this](const juce::File &chosen) { openProject(chosen, true); };
        root->openProjectFile = [this](const juce::File &chosen) {
            if (chosen.existsAsFile())
                openProject(chosen, false);
            else
                report("The project is unavailable: " + chosen.getFileName().toStdString());
        };
        // The Undo History's first action, as Live's "Open Live Set" row names the file.
        root->undoHistory.rootLabel = std::string(create ? "New Project: \u201c" : "Open Project: \u201c") +
                                      file.getFileName().toStdString() + "\u201d";
        window_ = std::make_unique<AdiWindow>(std::move(root), *commands_, !headlessProbe());
        if (settingsWindow_)
            settingsWindow_->setOwner(window_.get());
        applyWindowRenderer();
        window_->onClose = [this] { systemRequestedQuit(); };
        window_->setName("ADI - " + file.getFileNameWithoutExtension());
        // Where it was when the application last stood (window.places, WIN-02), at first run centred; full
        // screen again once it shows, so JUCE keeps the rectangle it goes back to.
        if (headlessProbe())
            window_->setSize(1200, 720);
        else if (standingAt)
            window_->setBounds(fromPlace(*standingAt));
        else
            fullScreen = restorePlace(*window_, *settings_, "main", 1200, 720);
        if (!headlessProbe())
            window_->place.save = [this] {
                std::string why;
                if (window_ && !keepPlace(*window_, *settings_, "main", why))
                    report("The window's place was not kept: " + why);
            };
        // The floating-window host, built before anything needs two windows (STEP-7-PLAN
        // 7.5). Its users arrive with the hosts' plug-in editors (collab/window.md, N8)
        // and the analyser device's big view (ADR-0183 d4).
        floating_ = std::make_unique<FloatingHost>(
            *root_, *commands_, document_->views(), document_->view(), [this](std::int64_t id) {
                // A view of no one device (id 0), such as the Channel EQ, lives as long as
                // the project.
                if (id == 0)
                    return true;
                const auto *e = document_->session().entryFor(id);
                return e && !e->retired;
            });
        // A plug-in's own window (Live 12 manual 23.3; N8, #391): the hosted editor at the
        // plug-in's size, in a floating window the root opens from a device's wrench. Its frame
        // runs on that window's clock; an error it reports reaches the Status Bar.
        root_->pluginHost = floating_.get();
        root_->openAnalyzer = [this](std::int64_t track) {
            const bool opened = showAnalyzerWindow(*floating_, *root_, track);
            if (opened)
                if (auto *pane = dynamic_cast<AnalysisPane *>(floating_->content("Analysis")))
                    pane->view.setMainMeterSource(mainMeterSource_);
            return opened;
        };
        root_->pluginEditor = [this](std::int64_t id, std::string &why) {
            AdiRootComponent::PluginEditorView out;
            auto *owner = document_.get();
            const auto generation = installGeneration_;
            auto *instance = owner->session().instanceFor(id);
            if (instance == nullptr || !instance->loaded()) {
                why = "The plug-in is not loaded, so it has no window.";
                return out;
            }
            const auto openingInstance = owner->session().deviceRuntimeToken(id);
            if (!owner->store().readOnly()) {
                const bool alreadyTracked = owner->hasPluginEditorState(id);
                if (!owner->beginPluginEditorState(id)) {
                    why = owner->error();
                    return out;
                }
                if (document_.get() != owner || generation != installGeneration_)
                    return out;
                if (!openingInstance.sameInstance(owner->session().deviceRuntimeToken(id))) {
                    why = "The plug-in changed before its window could open.";
                    return out;
                }
                out.onClose = [this, owner, generation, id, openingInstance, alreadyTracked](bool opened) {
                    if (document_.get() != owner)
                        return;
                    const auto current = owner->session().deviceRuntimeToken(id);
                    if (generation != installGeneration_ || !openingInstance.sameInstance(current)) {
                        // ParamOps cleared the displaced instance on detach/attach; leave any replacement intact.
                    } else if (!opened && !alreadyTracked) {
                        owner->abandonPluginEditorState(id);
                    } else if (opened && !owner->endPluginEditorState(id) && root_) {
                        root_->say(owner->error());
                    }
                    if (commands_)
                        commands_->manager.commandStatusChanged();
                };
            }
            auto editor = device::createEditorComponent(*instance, why);
            if (!editor)
                return out;
            auto *raw = editor.get();
            out.frame = [raw] {
                raw->frame();
                return raw->error();
            };
            out.gone = [raw] { return !raw->editor() || !raw->editor()->valid(); };
            out.alive = [this, owner, generation, id, openingInstance] {
                return document_.get() == owner && generation == installGeneration_ &&
                       openingInstance.sameInstance(owner->session().deviceRuntimeToken(id));
            };
            out.resizable = raw->editor() && raw->editor()->resizable(); // SC-328
            out.view = std::move(editor);
            return out;
        };
        // A test launch never takes the foreground from the person at the desk (WTS-01).
        window_->quiet = testLaunch();
        const auto icon = juce::ImageCache::getFromMemory(AdiAppResources::program_png,
                                                         AdiAppResources::program_pngSize);
        window_->setIcon(icon);
        window_->setVisible(true);
#if JUCE_LINUX
        if (auto *peer = window_->getPeer())
            peer->setIcon(icon);
#endif
        if (fullScreen && !headlessProbe())
            window_->setFullScreen(true);
        // A Mix View kept open in its own window opens there again.
        syncMixView(*floating_, *root_, true);
        if (!noAudio_ && !audioEngineOff_) // SC-385: an engine switched off stays off for the next project
            attachAudio();
        askLaunchPermissions();
        auto openNotice = document_->warning();
        if (const auto from = document_->store().upgradedFromMinor()) {
            const auto name = media::pathUtf8(document_->store().upgradeBackupPath().filename());
            openNotice = withWarning("Project upgraded from 1." + std::to_string(*from) +
                                     ". The original version was saved as " + name + ".", openNotice);
        }
        if (!openNotice.empty())
            root_->say(withWarning(root_->error(), openNotice));
        return true;
    }
    // SC-320 (ADR-0258 d16): the project opened with its plug-ins held off because one brought ADI down
    // as it loaded. Load all but that one, all of them, or keep them held off; each held-off device is a
    // placeholder that keeps its state, and the next ordinary open loads it again.
    void askHeldOff(const LoadingMarker &crashed) {
        const std::string who = crashed.name.empty() ? std::string() : "“" + crashed.name + "”";
        if (testLaunch()) {
            std::fprintf(stderr, "ADI: plug-ins held off: ADI closed while %s was loading in this project\n",
                         who.empty() ? "a plug-in" : crashed.name.c_str());
            return;
        }
        if (heldOffPrompt_ != nullptr) {
            heldOffPrompt_->toFront(true);
            return;
        }
        const auto text = juce::String::fromUTF8(
            ("ADI stopped loading " + (who.empty() ? std::string("a plug-in") : who) +
             " in this project — choose Keep Held Off to leave its plug-ins disabled.").c_str());
        auto *prompt = new juce::AlertWindow("Plug-ins held off", text, juce::MessageBoxIconType::WarningIcon);
        heldOffPrompt_ = prompt;
        if (!who.empty())
            prompt->addButton(juce::String::fromUTF8(("Load All but " + who).c_str()), 1,
                              juce::KeyPress(juce::KeyPress::returnKey));
        prompt->addButton("Load All", 2);
        prompt->addButton("Keep Held Off", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        const auto asked = installGeneration_;
        prompt->enterModalState(
            true, juce::ModalCallbackFunction::create([this, asked, crashed](int chosen) {
                if (chosen == 0 || !document_ || installGeneration_ != asked || projectOpen_ || installingDocument_ || audioExport_)
                    return;
                const juce::ScopedValueSetter<bool> installing(installingDocument_, true);
                auto &plugins = projectPlugins_;
                plugins.holdOff->scope = chosen == 1 ? PluginHoldOff::Scope::One : PluginHoldOff::Scope::None;
                plugins.holdOff->format = crashed.format;
                plugins.holdOff->uid = crashed.uid;
                // Loading them again is guarded as the open was: another crash asks again.
                const ScopedLoadingMarker marker(plugins.guard.get(), document_->store().path());
                const auto woke = document_->wakeMissingPlugins();
                if (root_)
                    root_->say(woke == 0 ? std::string("No held-off plug-in could be loaded.")
                                         : std::to_string(woke) + (woke == 1 ? " plug-in" : " plug-ins") + " loaded.");
            }),
            true);
    }
    AdiRootComponent::RecordingInput prepareAudioRecording(std::function<void(bool)> complete) {
        using RecordingInput = AdiRootComponent::RecordingInput;
        reopenBackgroundAudioForPlayback();
        if (!manager_.getCurrentAudioDevice() ||
            settings_->get("audio.inputDevice").get<std::string>() == kNoInputDevice)
            return RecordingInput::ready;
        const auto snapshot = document_->view().current();
        if (!snapshot)
            return RecordingInput::ready;
        const auto armed = armedTracks(snapshot->tracks, document_->recordStates());
        const bool needsInput = std::ranges::any_of(armed.audio, [&](std::int64_t id) {
            const auto *track = snapshot->findTrack(id);
            return track && track->inputRef != kResamplingInput;
        });
        if (!needsInput)
            return RecordingInput::ready;
        const auto permission = audioInputPermission();
        if (permission == AudioInputPermission::denied) {
            root_->say("Microphone access is off. Allow ADI in your system privacy settings to record audio.");
            return RecordingInput::unavailable;
        }
        if (permission == AudioInputPermission::notDetermined) {
            afterAudioPermission_ = std::move(complete);
            if (!audioPermissionPending_) {
                audioPermissionPending_ = true;
                requestAudioInputPermission([this](bool granted) {
                    if (juce::JUCEApplicationBase::getInstance() != this)
                        return;
                    audioPermissionPending_ = false;
                    if (auto continuation = std::exchange(afterAudioPermission_, {}))
                        continuation(granted);
                });
            }
            return RecordingInput::waiting;
        }
        systemRecordingInput_ = settings_->get("audio.inputDevice").get<std::string>().empty();
        if (const auto why = openRecordingInput(manager_, *settings_, bridge_.get()); why.isNotEmpty()) {
            root_->say(why.toStdString());
            return RecordingInput::unavailable;
        }
        return RecordingInput::ready;
    }
    // The director's rule (1 December 2026): ADI asks at launch for every permission it needs, so none is
    // first met as a greyed control. Once per launch, never in a test, probe or smoke run.
    //   Microphone: asked while undecided. Without it no input opens, Input Config stays grey and no
    //     armed track reaches the prompt at Record. Granted, the input chosen in Settings opens now.
    //   Local Network (macOS 15+): Ableton Link and the network plug-in server browse use it. macOS asks
    //     on the first local packet, so one bounded browse sends it at launch.
    //   Files: the projects folder in Documents is protected. Reading it once asks now, not at a save.
    //   MIDI needs no permission on macOS; files chosen in a dialog need none either.
    void askLaunchPermissions() {
        if (std::exchange(launchPermissionsAsked_, true) || testLaunch() || headlessProbe() || noAudio_)
            return;
        if (askMicrophoneAtLaunch(audioInputPermission(), true) && !audioPermissionPending_) {
            audioPermissionPending_ = true;
            requestAudioInputPermission([this](bool granted) {
                if (juce::JUCEApplicationBase::getInstance() != this)
                    return;
                audioPermissionPending_ = false;
                if (granted)
                    openInputAfterPermission();
                else if (root_)
                    root_->say("Microphone access was not allowed. Settings > Audio shows how to turn it on.");
                // A Record pressed while the prompt was open goes on with the answer.
                if (auto continuation = std::exchange(afterAudioPermission_, {}))
                    continuation(granted);
            });
        }
#if JUCE_MAC
        localNetworkProbe_ = std::async(std::launch::async, [] {
            net::PluginServerDiscovery discovery;
            discovery.setEnabled(true);
            std::string ignored;
            (void)discovery.browse({std::chrono::milliseconds(300), std::nullopt}, ignored);
        });
        const auto chosen = settings_->get("files.projectsFolder");
        auto folder = chosen.is_string() && !chosen.get_ref<const std::string &>().empty()
                          ? juce::File(juce::String::fromUTF8(chosen.get_ref<const std::string &>().c_str()))
                      : juce::SystemStats::getEnvironmentVariable("ADI_HOME", {}).isEmpty()
                          ? juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                          : juce::File{};
        while (folder != juce::File{} && !folder.isDirectory() && folder.getParentDirectory() != folder)
            folder = folder.getParentDirectory();
        if (folder != juce::File{} && folder.isDirectory())
            (void)folder.getNumberOfChildFiles(juce::File::findFilesAndDirectories);
#endif
    }
    // Microphone access arrived: open the input Settings > Audio keeps, as the startup would have.
    void openInputAfterPermission() {
        if (!bridge_)
            return;
        const auto setup = audioStartupSetup(*settings_);
        if (!manager_.getCurrentAudioDevice() &&
            (setup.outputDeviceName != kNoOutputDevice || setup.inputDeviceName.isEmpty()))
            return;
        if (setup.inputDeviceName == kNoInputDevice)
            return;
        const auto error = openAudioDevice(manager_, setup, *settings_, true);
        // A failed input can still leave an intentional output-only fallback open.
        auto *opened = manager_.getCurrentAudioDevice();
        if (bridge_ && (error.isEmpty() || (opened && opened->isOpen() && !opened->getActiveOutputChannels().isZero())))
            bridge_->acknowledgeDeviceSetup();
        if (error.isNotEmpty() && root_)
            root_->say(error.toStdString());
        applyInputChannels();
    }
    void selectPlatformAudioDriver() {
#if JUCE_LINUX
        // Use the same preference and fallback on startup and with the engine off.
        (void)selectDefaultAudioDriver(manager_, settings_->get("audio.linuxBackend").get<std::string>());
#else
        (void)selectDefaultAudioDriver(manager_);
#endif
    }
    void attachAudio() {
        const auto setup = audioStartupSetup(*settings_);
        const auto requested = audioStartupDriver(*settings_);
        std::function<void(const std::string &)> openingDevice;
        if (projectPlugins_.guard->starting() && startupScanJob_ == 0) {
            auto devices = requested.empty() ? std::string("system driver") : requested;
            devices += " / " + (setup.outputDeviceName.isEmpty() ? std::string("system output") : setup.outputDeviceName.toStdString());
            if (setup.inputDeviceName.isNotEmpty() && setup.inputDeviceName != kNoInputDevice)
                devices += " / " + setup.inputDeviceName.toStdString();
            projectPlugins_.guard->step("audio", devices);
            openingDevice = [this](const std::string &name) { projectPlugins_.guard->progress(name); };
        }
        const auto audioProblem = [this](std::string message) {
            if (!root_) {
                report(message);
                return;
            }
            if (diagnosticLog_)
                diagnosticLog_->write("Audio device", message);
            root_->status.setAudioDeviceProblem(juce::String::fromUTF8(message.c_str()));
            root_->say(std::move(message));
        };
        const bool matched = requested.empty() || selectAudioDriver(manager_, requested);
        if (requested.empty())
            selectPlatformAudioDriver();
        // SC-375: a driver or device that will not open is said, and the rest goes on: the callback below
        // is attached whatever opened, so a device chosen afterwards in Settings plays at once. Returning
        // here left it unattached, and a device chosen later opened, showed its latency and stayed
        // silent, Play not moving, until the project was opened again.
        if (!matched)
            audioProblem("The audio driver \"" + requested + "\" is not available. Choose one in Settings > Audio.");
        // The devices named, an empty one the system's, then the channels each device's record keeps
        // in use: Live's 1, 2 and 1/2 in and out where none is kept (N20; Live 12 manual 17.2).
        else if (const auto error = openAudioDevice(manager_, setup, *settings_,
                                                    audioInputPermission() == AudioInputPermission::granted, openingDevice);
                 error.isNotEmpty())
            audioProblem(error.toStdString());
        attachAudioCallback(setup.bufferSize);
    }
    void attachAudioCallback(int requestedBufferSize) {
        if (document_)
            document_->stopDetachedTransport();
        if (document_)
            document_->configureGraphWorkers([this](std::int32_t granted) -> std::uint32_t {
                if (!settings::graphWorkersEnabled(settings_->get(settings::kGraphWorkersKey), granted))
                    return 0;
                // The device callback also renders. The graph caps this further by its available work.
                const auto cores = std::thread::hardware_concurrency();
                return cores > 1 ? (std::min)(cores - 1U, static_cast<unsigned>(engine::RenderWorkers::maximum))
                                 : 0U;
            }, settings::kGraphWorkersMinimumFrames);
        // The keyboard into the session (N60): the ports' rings drained in the device callback, in
        // front of the document's process.
        const auto levelDb = settings_->get(settings::kStandalonePreviewLevelKey).get<float>();
        // The output feed goes in wherever a port host will read it (never in a smoke run), whether or
        // not the host exists yet: the first project's audio is attached before startAfterFirstOpen()
        // makes the host, and a processor made without the feed kept hardware MIDI outputs silent until
        // another project was opened. The host discards what was queued before it took the feed.
        live_ = std::make_unique<LiveMidiProcessor>(document_.get(), midiFeed_, samplePreview_,
                                                   juce::Decibels::decibelsToGain(levelDb),
                                                   smokeOutput_ == juce::File{} ? &midiOutputFeed_ : nullptr);
        refreshTestTone();
        bridge_ = std::make_unique<device::DeviceBridge>(*live_);
        bridge_->setRequestedBlockSize(requestedBufferSize);
        manager_.addAudioCallback(bridge_.get());
        applyInputChannels(); // the tracks' monitoring inputs (N65)
        // The meters are the session's strips', which outlive a device change; a strip bound
        // while the session had none for its track finds it now.
        if (root_) {
            root_->mixer.resolveMeters();
            root_->mixerView.resolveMeters();
        }
        // Another size than requested is the driver's grant, not an error (ADR-0049 d3, ADR-0145 d5):
        // noted in the Status Bar, shown on Settings > Audio.
        if (root_ && bridge_->mismatchReport().isNotEmpty())
            root_->say("Audio buffer: " + bridge_->mismatchReport().toStdString());
    }
    // Take Snapshot: the name prompt is pre-filled with the project's name and
    // the time (ADR-0203 d13); the snapshot is history metadata, not an edit.
    void promptSnapshot() {
        if (snapshotPrompt_ != nullptr) {
            snapshotPrompt_->toFront(true);
            return;
        }
        const auto now = juce::Time::getCurrentTime();
        const auto micros = now.toMilliseconds() * 1000;
        const int offset = now.getUTCOffsetSeconds() / 60;
        auto *prompt = new juce::AlertWindow("Take Snapshot", "Name this point in the history.",
                                             juce::MessageBoxIconType::NoIcon);
        prompt->addTextEditor("name", juce::String(document_->snapshotName(micros, offset)));
        prompt->addButton("Take Snapshot", 1, juce::KeyPress(juce::KeyPress::returnKey));
        prompt->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        snapshotPrompt_ = prompt;
        prompt->enterModalState(
            true, juce::ModalCallbackFunction::create(documentPromptReply(
                root_, prompt, [this, micros, offset, generation = installGeneration_](juce::AlertWindow &dialog, int chosen) {
                    if (chosen != 1 || generation != installGeneration_ || installingDocument_ ||
                        projectOpen_ || projectSave_ || quitPending() || !document_)
                        return;
                    const auto name = dialog.getTextEditorContents("name").toStdString();
                    const auto taken = document_->takeSnapshot(name, micros, offset);
                    if (taken.ok) {
                        const auto snapshots = History(document_->store()).listSnapshots();
                        if (std::count_if(snapshots.begin(), snapshots.end(), [](const auto &point) { return !point.automatic; }) >= 2)
                            requestProjectBackup();
                        // A snapshot is history metadata, not an edit: the project's generation does not
                        // move, so the frame that refreshes an open Undo History never runs for it.
                        if (root_ && root_->undoHistory.isShowing())
                            root_->undoHistory.refresh();
                    }
                    if (root_)
                        root_->say(taken.ok
                            ? withWarning("Snapshot taken: " + taken.name, document_->pluginStateWarning())
                            : taken.error);
                })),
            true);
    }
    void promptDevicePreset(const DevicePanelData &target, std::optional<rows::DeviceChain> chain = {}) {
        if (!root_ || !document_)
            return;
        if (presetPrompt_) {
            presetPrompt_->toFront(true);
            return;
        }
        const auto library = userLibraryPath();
        if (library.empty()) {
            root_->say("Choose a User Library folder in Settings before saving a preset.");
            return;
        }
        const auto source = appliedSource(document_->store());
        auto *prompt = new juce::AlertWindow("Save Preset", chain ? "Name this chain preset." : "Name this device preset.",
                                             juce::MessageBoxIconType::NoIcon);
        prompt->addTextEditor("name", juce::String::fromUTF8(chain ? chain->name.c_str() : target.name.c_str()));
        prompt->addButton("Save Preset", 1, juce::KeyPress(juce::KeyPress::returnKey));
        prompt->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        presetPrompt_ = prompt;
        prompt->enterModalState(
            true, juce::ModalCallbackFunction::create(documentPromptReply(root_, prompt,
                [this, target, source, library, chain, generation = installGeneration_](juce::AlertWindow &dialog, int chosen) {
                    if (chosen != 1 || generation != installGeneration_ || installingDocument_ || !root_ || !document_)
                        return;
                    if (!source.sameConnection(appliedSource(document_->store())) || library != userLibraryPath()) {
                        root_->say("The project or User Library changed. Open Save Preset again.");
                        return;
                    }
                    std::filesystem::path saved;
                    const auto name = dialog.getTextEditorContents("name").trim().toStdString();
                    // A mapped knob can turn while the name is typed.
                    if (chain && !root_->settleHeldEdits()) return;
                    const auto ok = chain ? document_->saveChainPreset(target, chain->id, library, name, saved)
                                          : document_->saveDevicePreset(target, library, name, saved);
                    if (!ok) {
                        root_->say(document_->error());
                        return;
                    }
                    root_->say("Saved preset " + media::pathUtf8(saved.stem()) + ".");
                    refreshDevicePresets();
                })),
            true);
    }
    void saveDefaultPreset(const DevicePanelData &target) {
        const auto owner = juce::Component::SafePointer<AdiRootComponent>(root_);
        auto *document = document_.get();
        const auto current = [&] { return owner && root_ == owner.getComponent() && document_.get() == document; };
        if (!document || !current()) return;
        const auto library = userLibraryPath();
        if (library.empty()) {
            owner->say("Choose a User Library folder in Settings before saving a default preset.");
            return;
        }
        const bool valid = document->deviceTargetCurrent(target.id, target.runtime, target.instance);
        if (!current()) return;
        if (!valid) {
            owner->say("That device changed. Open its menu again.");
            return;
        }
        const bool saved = document->saveDefaultDevicePreset(target, library);
        if (current())
            owner->say(saved ? "Saved default preset for " + target.name + "." : document->error());
    }
    static preset::Preset readBrowserPreset(const std::filesystem::path &path) {
        auto values = preset::read(path);
        if (media::pathUtf8(path.parent_path().filename()) != preset::deviceKey(values.device))
            throw std::runtime_error("This preset belongs under a different device.");
        return values;
    }

    std::optional<rows::PluginRef> installedPresetDevice(const preset::Identity &identity, bool midiTrack) const {
        if (identity.format != "internal")
            for (const auto &plugin : root_->browser.plugins().plugins)
                if (preset::Identity{plugin.format, plugin.uid, plugin.shellId} == identity)
                    return pluginReference(plugin, midiTrack);
        return {};
    }

    bool isColorCabDevice(std::int64_t id) const {
        const auto *entry = document_ ? document_->session().entryFor(id) : nullptr;
        return entry && entry->resolvedFormat == "internal" && entry->resolvedUid == "org.adidaw.builtin.color-cab";
    }

    struct ColorCabEdit {
        ProjectDocument::SampleEditJob job;
        std::future<PreparedSampleAssignment> result;
        engine::DeviceRuntimeToken runtime;
        std::uint64_t generation = 0;
        std::int64_t device = 0;
        bool hotSwap = false;
    };

    bool colorCabEditCurrent(const ColorCabEdit &edit) const {
        if (!document_ || edit.generation != installGeneration_)
            return false;
        const auto *entry = document_->session().entryFor(edit.device);
        const auto expected = edit.runtime.claimIdentity();
        return entry && !entry->retired && !expected.expired() &&
               !expected.owner_before(entry->runtimeIdentity) && !entry->runtimeIdentity.owner_before(expected);
    }

    bool startColorCabEdit(std::int64_t id, const auto &makeJob, bool hotSwap = false) {
        if (!root_ || !document_) return false;
        if (colorCabEdit_) {
            root_->say("A Color Cab colour is already being built.");
            return false;
        }
        try {
            auto job = makeJob();
            auto result = std::async(std::launch::async, [job] { return ProjectDocument::captureSampleEdit(job); });
            colorCabEdit_.emplace(ColorCabEdit{std::move(job), std::move(result),
                document_->session().deviceRuntimeToken(id), installGeneration_, id, hotSwap});
            return true;
        } catch (const std::exception &error) {
            root_->say(error.what());
            return false;
        }
    }

    void stopImport() {
        importStop_.request_stop();
        if (import_.joinable())
            import_.join();
    }

    void waitColorCabEdit() {
        if (colorCabEdit_) {
            colorCabEdit_->result.wait();
            colorCabEdit_.reset();
        }
    }

    void pollColorCabEdit() {
        if (!colorCabEdit_ || colorCabEdit_->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        auto edit = std::move(*colorCabEdit_);
        colorCabEdit_.reset();
        if (!root_ || !document_ || edit.generation != installGeneration_)
            return;
        if (!colorCabEditCurrent(edit)) {
            root_->say("The Color Cab changed while its colour was being built.");
            return;
        }
        try {
            if (!document_->applySampleEdit(edit.result.get(), edit.job)) {
                root_->say(document_->error());
                return;
            }
            if (edit.hotSwap && hotSwap_ && hotSwap_->expected.id == edit.device &&
                edit.runtime.sameInstance(hotSwap_->expected.runtime)) {
                leaveHotSwap();
                root_->devices.chose(edit.device);
            }
            root_->say({});
        } catch (const std::exception &error) {
            root_->say(error.what());
        }
    }

    void leaveHotSwap() {
        hotSwap_.reset();
        if (root_)
            root_->browser.setHotSwap(std::nullopt);
    }

    void beginHotSwap(const DevicePanelData &target, std::optional<std::int32_t> slot) {
        if (!root_ || !document_ || root_->arrangement.geometry.selection.track != target.track)
            return;
        const auto info = document_->hotSwapTarget(target);
        if (!info) {
            root_->say(document_->error());
            return;
        }
        if (hotSwap_ && hotSwap_->expected.id == target.id && hotSwap_->expected.instance == target.instance &&
            hotSwap_->slot == slot) {
            leaveHotSwap();
            return;
        }
        if (!root_->browser.isVisible() && !root_->command(AppCommands::ToggleBrowser))
            return;
        if (!root_->browser.isShowing()) {
            root_->say("Show the Browser beside Device View to use Hot-Swap.");
            return;
        }
        hotSwap_ = SwapTarget{target, slot};
        root_->browser.setHotSwap(BrowserPanel::HotSwapFilter{info->subtype, target.name, slot.has_value()});
        root_->browser.search.grabKeyboardFocus();
    }

    bool swapBrowserChoice(const BrowserPanel::HotSwapChoice &choice) {
        if (!root_ || !document_ || !hotSwap_)
            return false;
        const auto target = hotSwap_->expected;
        if (root_->arrangement.geometry.selection.track != target.track || !document_->hotSwapTarget(target)) {
            leaveHotSwap();
            root_->say("Choose a current device to use Hot-Swap.");
            return false;
        }
        try {
            using Kind = BrowserPanel::HotSwapChoice::Kind;
            std::int64_t device = 0;
            switch (choice.kind) {
            case Kind::Builtin:
                device = document_->hotSwapBuiltin(target, choice.uid);
                break;
            case Kind::Plugin:
                if (choice.plugin)
                    device = document_->hotSwapPlugin(target, pluginReference(*choice.plugin, false));
                break;
            case Kind::Preset: {
                auto values = readBrowserPreset(choice.path);
                const auto installed = installedPresetDevice(values.device, false);
                device = document_->hotSwapPreset(target, std::move(values), installed);
                break;
            }
            case Kind::Sample:
                if (hotSwap_->slot && isColorCabDevice(target.id)) {
                    const auto slot = *hotSwap_->slot;
                    const auto now = juce::Time::currentTimeMillis() * 1000;
                    return startColorCabEdit(target.id, [&] { return document_->sampleEditJob(target.id, slot, choice.path, now); }, true);
                }
                if (hotSwap_->slot && document_->hotSwapSample(target, *hotSwap_->slot, choice.path,
                                                               juce::Time::currentTimeMillis() * 1000))
                    device = target.id;
                break;
            }
            if (!device) {
                root_->say(document_->error().empty() ? "Choose a compatible Hot-Swap replacement." : document_->error());
                return false;
            }
            leaveHotSwap();
            root_->devices.chose(device);
            root_->devices.repaint();
            if (const auto *entry = document_->session().entryFor(device); entry && entry->placeholder)
                root_->say("The replacement device could not start. " + entry->error);
            else
                root_->say({});
            return true;
        } catch (const std::exception &e) {
            root_->say(e.what());
            return false;
        }
    }

    bool loadDevicePreset(const std::filesystem::path &path) {
        if (!root_ || !document_)
            return false;
        const auto track = root_->arrangement.geometry.selection.track;
        const auto current = document_->view().current();
        const auto *row = current ? current->findTrack(track) : nullptr;
        if (!row) {
            root_->say("Select a track to load the device preset.");
            return false;
        }
        try {
            auto values = readBrowserPreset(path);
            const auto installed = installedPresetDevice(values.device, row->kind == "midi" || row->kind == "instrument");
            const auto id = document_->loadDevicePreset(std::move(values), track, root_->devices.insertPoint(), installed);
            if (!id) {
                root_->say(document_->error());
                return false;
            }
            if (const auto *entry = document_->session().entryFor(id); entry && entry->placeholder)
                root_->say("The preset device could not start. " + entry->error);
            else
                root_->say({});
            root_->devices.repaint();
            return true;
        } catch (const std::exception &e) {
            root_->say(e.what());
            return false;
        }
    }
    using SaveKind = ProjectDocument::SaveKind;
    using SavePhase = ProjectDocument::SaveProgress::Phase;

    // Save As uses the chosen song folder. Keep the existing project in use
    // until the owner has successfully switched its Store to the finished copy.
    using CreateSaveFolder = std::function<bool(const std::filesystem::path &, std::error_code &)>;
    void saveAs(const juce::File &file, StoreFileCollision collision = StoreFileCollision::Fail,
                const media::FileIdentity *expectedTarget = nullptr,
                const CreateSaveFolder &createFolder = [](const std::filesystem::path &folder, std::error_code &error) {
                    return std::filesystem::create_directory(folder, error);
                }) {
        if (!document_ || !root_ || !window_ || projectOpen_ || projectSave_ || installingDocument_ ||
            quitPending())
            return;
        if (audioExport_ || document_->exporting()) {
            root_->say(kExportEditRefusal);
            return;
        }
        const auto path = pathFromUtf8(file.getFullPathName().toStdString());
        std::error_code folderError;
        const bool created = createFolder(path.parent_path(), folderError);
        if (folderError) {
            root_->say("Cannot create the project folder: " + folderError.message());
            return;
        }
        startProjectSave(file, path, root_->needsFirstSave ? SaveKind::firstSave : SaveKind::as,
                         created, collision, expectedTarget);
    }
    // N6: the first save chose the unnamed song's own file (the chooser suggests Untitled.adi, which
    // resolves to <Projects>/Untitled/Untitled.adi). Nothing is copied: the song keeps its file,
    // its folder and its media, and stops being unnamed, so closing it no longer discards it or
    // removes its folder. Plug-in states are written into the file as a save does.
    void keepUnnamedProjectInPlace(const juce::File &file) {
        if (!document_->keepUnnamedInPlace()) {
            root_->say(document_->error());
            return;
        }
        startupRecoveryPending_ = false;
        untitledIdentity_.reset();
        untitledFolder_.clear();
        root_->needsFirstSave = false;
        if (!testLaunch()) {
            commands_->rememberProject(file);
            window_->menu()->menuItemsChanged();
        }
        commands_->manager.commandStatusChanged();
        if (diagnosticLog_)
            diagnosticLog_->write("Saved project as", file.getFileName().toStdString());
        window_->setName("ADI - " + file.getFileNameWithoutExtension());
        root_->undoHistory.projectSavedAs(file.getFileName().toStdString());
        // As a Save As that succeeded: nothing to say unless a plug-in's state could not be read.
        if (const auto &warning = document_->pluginStateWarning(); !warning.empty())
            root_->say(withWarning("Project saved.", warning));
        requestProjectBackup();
    }
    void requestSaveAs(const juce::File &chosenFile, int templateCommand = 0) {
        if (!document_ || !root_ || !window_ || projectOpen_ || projectSave_ || installingDocument_ ||
            quitPending())
            return;
        const auto file = templateCommand ? chosenFile : songProjectFile(chosenFile);
        const auto publish = [this, file, templateCommand](StoreFileCollision collision, const media::FileIdentity *identity) {
            if (!templateCommand) {
                saveAs(file, collision, identity);
                return;
            }
            if (!document_ || !root_ || projectOpen_ || projectSave_ || installingDocument_ ||
                quitPending())
                return;
            startProjectSave(file, pathFromUtf8(file.getFullPathName().toStdString()), SaveKind::projectTemplate,
                             false, collision, identity, false, templateCommand == AppCommands::SaveDefaultSet);
        };
        const auto destination =
            file == juce::File{} ? std::filesystem::path{} : pathFromUtf8(file.getFullPathName().toStdString());
        switch (saveAsTarget(destination, document_->store().path(), !templateCommand && root_->needsFirstSave)) {
        case SaveAsTarget::needsName:
            root_->say("Choose a name for the project.");
            return;
        case SaveAsTarget::newFile:
            publish(StoreFileCollision::Fail, nullptr);
            return;
        case SaveAsTarget::keepInPlace:
            keepUnnamedProjectInPlace(file);
            return;
        case SaveAsTarget::alreadyOpenHere:
            root_->say("The current project is already at this location. Choose another name or folder.");
            return;
        case SaveAsTarget::replaceExisting:
            break;
        }
        std::error_code error;
        const auto expected = media::readFileIdentity(destination, error);
        if (!expected) {
            root_->say("Save As could not identify the existing project: " + error.message());
            return;
        }
        const auto options = juce::MessageBoxOptions{}
                                 .withIconType(juce::MessageBoxIconType::WarningIcon)
                                 .withTitle("Replace project?")
                                 .withMessage(file.getFullPathName())
                                 .withButton(juce::MessageBoxButtonOptions("Cancel", 0)
                                                 .withRole(juce::MessageBoxButtonRole::cancel).withPreferredAction())
                                 .withButton(juce::MessageBoxButtonOptions("Replace", 1)
                                                 .withRole(juce::MessageBoxButtonRole::destroy))
                                 .withAssociatedComponent(window_.get());
        replaceProjectPrompt_.emplace(juce::AlertWindow::showScopedAsync(options,
            [this, publish, generation = installGeneration_, identity = *expected](int result) {
                if (generation == installGeneration_ && result == 1)
                    publish(StoreFileCollision::ReplaceConfirmed, &identity);
                juce::MessageManager::callAsync([this, generation] {
                    if (juce::JUCEApplicationBase::getInstance() == this && generation == installGeneration_)
                        replaceProjectPrompt_.reset();
                });
            }));
    }
    // Save a Copy, once the chooser has a file. The Status Bar says where it went, since nothing
    // else in the window changes.
    void saveCopy(const juce::File &file, bool keepUndoHistory) {
        if (!document_ || !root_ || projectOpen_ || projectSave_ || installingDocument_ ||
            quitPending())
            return;
        startProjectSave(file, pathFromUtf8(file.getFullPathName().toStdString()), SaveKind::copy, false,
                         StoreFileCollision::Fail, nullptr, keepUndoHistory);
    }
    static void removeEmptySaveFolder(const std::filesystem::path &folder) {
        std::error_code error;
        if (std::filesystem::is_directory(std::filesystem::symlink_status(folder, error)))
            std::filesystem::remove(folder, error);
    }
    void startProjectSave(const juce::File &file, const std::filesystem::path &path, SaveKind kind, bool createdFolder,
                          StoreFileCollision collision = StoreFileCollision::Fail,
                          const media::FileIdentity *expectedTarget = nullptr, bool keepUndoHistory = false,
                          bool makeDefault = false) {
        const auto before = !ProjectDocument::savesCopy(kind) ? document_->deviceCopyIdentity() : std::string{};
        if (!document_->startSave(path, kind, collision, expectedTarget, keepUndoHistory)) {
            if (createdFolder)
                removeEmptySaveFolder(path.parent_path());
            root_->say(document_->error());
            return;
        }
        projectSave_.emplace(PendingProjectSave{file, kind, before, {}, createdFolder, false, false, makeDefault});
        if (!testLaunch()) {
            saveProgress_ = std::make_unique<ProjectProgressWindow>(
                kind == SaveKind::projectTemplate ? "Save Live Set As Template" :
                kind == SaveKind::copy ? "Save a Copy" : "Save ADI Project As", file, window_.get());
            updateProjectSave();
        }
    }
    void requestProjectSaveCancellation() {
        if (!projectSave_ || !saveProgress_ || !saveProgress_->cancelled() ||
            projectSave_->cancelling || projectSave_->switched)
            return;
        projectSave_->cancelling = true;
        document_->cancelSave();
        saveProgress_->showStage(juce::String::fromUTF8(saveCancellingLabel().c_str()));
    }
    static bool saveFinished(SavePhase phase) noexcept {
        return phase == SavePhase::succeeded || phase == SavePhase::cancelled || phase == SavePhase::failed;
    }
    void updateProjectSave() {
        if (!projectSave_)
            return;
        const auto progress = document_->saveProgress();
        if (!progress)
            return;
        if (progress->switched && !projectSave_->switched) {
            projectSave_->switched = true;
            const auto after = document_->deviceCopyIdentity();
            for (auto &copied : deviceClipboard_)
                if (copied.sourceFile == projectSave_->sourceIdentity)
                    copied.sourceFile = after;
            commands_->clipClipboard().rebase(projectSave_->sourceIdentity, after, document_->store());
            untitledIdentity_.reset();
            untitledFolder_.clear();
            root_->needsFirstSave = false;
            if (!testLaunch()) {
                commands_->rememberProject(juce::File(juce::String::fromUTF8(media::pathUtf8(document_->store().path()).c_str())));
                window_->menu()->menuItemsChanged();
            }
            commands_->manager.commandStatusChanged();
            if (diagnosticLog_)
                diagnosticLog_->write("Saved project as", projectSave_->file.getFileName().toStdString());
            window_->setName("ADI - " + projectSave_->file.getFileNameWithoutExtension());
            root_->undoHistory.projectSavedAs(projectSave_->file.getFileName().toStdString());
            if (saveProgress_)
                saveProgress_->disableCancel();
        }
        if (saveFinished(progress->phase)) {
            finishProjectSave(progress->phase, true);
            return;
        }
        if (!saveProgress_ || projectSave_->cancelling)
            return;
        if (const auto label = saveStageLabel(progress->phase); !label.empty()) {
            const double fraction = progress->phase == SavePhase::copying && progress->pagesTotal > 0
                                        ? std::clamp(static_cast<double>(progress->pagesDone) /
                                                         static_cast<double>(progress->pagesTotal),
                                                     0.0, 1.0)
                                        : -1.0;
            saveProgress_->showStage(juce::String::fromUTF8(label.c_str()), fraction);
        }
    }
    void finishProjectSave(SavePhase phase, bool showOutcome) {
        auto save = std::move(*projectSave_);
        projectSave_.reset();
        saveProgress_.reset();
        const bool saved = phase == SavePhase::succeeded;
        if (save.switched || (saved && !ProjectDocument::savesCopy(save.kind))) {
            untitledIdentity_.reset();
            untitledFolder_.clear();
        }
        if (!saved && !save.switched && save.createdFolder)
            removeEmptySaveFolder(pathFromUtf8(save.file.getParentDirectory().getFullPathName().toStdString()));
        std::string defaultError;
        if (saved && save.kind == SaveKind::projectTemplate) {
            if (save.makeDefault && settings_->set("files.startTemplate", save.file.getFullPathName().toStdString(),
                                                  {settings::Actor::User, {}, juce::Time::currentTimeMillis() * 1000}, defaultError))
                settings_->save(defaultError);
            startLibrary(true);
        }
        if (showOutcome && root_) {
            auto message = document_->warning();
            if (phase == SavePhase::failed)
                message = withWarning(document_->error(), message);
            else if (phase == SavePhase::cancelled)
                message = withWarning("Project save cancelled.", message);
            else if (saved && save.kind == SaveKind::projectTemplate)
                message = withWarning(("Saved " + save.file.getFileName() + ".").toStdString(), withWarning(defaultError, message));
            else if (saved && save.kind == SaveKind::copy)
                message = withWarning(("Saved a copy as " + save.file.getFileName() + ".").toStdString(), message);
            else if (saved && !message.empty())
                message = withWarning("Project saved.", message);
            root_->say(save.takeWarning + message);
        }
        document_->clearSave();
        if (saved && !ProjectDocument::savesCopy(save.kind))
            requestProjectBackup();
        const bool quit = std::exchange(quitAfterProjectSave_, false);
        if (showOutcome && saved && quit)
            systemRequestedQuit();
    }
    void stopProjectSave() {
        if (!projectSave_ || !document_)
            return;
        const auto initial = document_->saveProgress();
        if (initial && initial->switched)
            projectSave_->switched = true;
        if (!projectSave_->switched)
            document_->cancelSave();
        while (const auto progress = document_->saveProgress()) {
            if (progress->switched)
                projectSave_->switched = true;
            if (saveFinished(progress->phase)) {
                finishProjectSave(progress->phase, false);
                return;
            }
            document_->advanceSave();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        finishProjectSave(SavePhase::cancelled, false);
    }
    // Collect and Export, once the chooser has a file: on a worker the application owns, so the
    // window keeps working and a project opened meanwhile does not wait for it; the Status Bar says it
    // runs, then how it ended. One at a time.
    void collectAndExport(const juce::File &file, media::ArchiveControl control = {}, bool keepUndoHistory = false) {
        if (!document_ || !root_ || projectOpen_ || projectSave_ || installingDocument_ ||
            quitPending())
            return;
        if (export_.joinable()) {
            root_->say("Collect and Export is already running.");
            return;
        }
        auto lease = render::tryStartHeavyJob("Collect and Export");
        if (!lease) {
            const auto running = render::currentHeavyJob();
            root_->say((running ? running->label : std::string("Another job")) + " is already running.");
            return;
        }
        ProjectDocument::ExportJob job;
        if (!document_->prepareCollectAndExport(pathFromUtf8(file.getFullPathName().toStdString()), job, keepUndoHistory)) {
            root_->say(document_->error());
            return;
        }
        exportName_ = file.getFileName().toStdString();
        std::promise<StoreFileResult> completion;
        auto result = completion.get_future();
        try {
            export_ = std::thread([job = std::move(job), control = std::move(control), lease = std::move(lease),
                                   completion = std::move(completion)]() mutable {
                const std::stop_callback cancel(control.stop, [&] { lease->requestStop(); });
                control.stop = lease->stopToken();
                lease->setStage(render::HeavyJobPhase::rendering);
                completion.set_value_at_thread_exit(ProjectDocument::runCollectAndExport(job, control));
            });
        } catch (const std::system_error &error) {
            root_->say(std::string("Cannot start Collect and Export: ") + error.what());
            return;
        }
        exportResult_ = std::move(result);
        root_->say(withWarning("Collecting and exporting to " + exportName_ + "...", document_->pluginStateWarning()));
    }
    void showExportQuitProgress() {
        constexpr auto message = "Finishing Collect and Export before quitting…";
        if (root_ && root_->error() != message) root_->say(message);
    }
    void pollCollectAndExport() {
        if (!exportResult_.valid()) return;
        if (exportResult_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            if (quitAfterExport_) showExportQuitProgress();
            return;
        }
        const auto result = exportResult_.get();
        export_.join(); // the result becomes ready at thread exit
        if (root_)
            root_->say(withWarning(result.ok ? "Exported " + exportName_ : "Collect and Export failed: " + result.error,
                                   result.warning));
        if (quitAfterExport_) {
            quitAfterExport_ = false;
            systemRequestedQuit();
        }
    }
    void advanceQuitExportProbe() {
        const auto probe = quitExportProbe_;
        if (!probe->started) {
            probe->started = true;
            collectAndExport(probe->zip, {{}, [probe](media::ArchiveProgress progress) {
                if (progress.phase == media::ArchivePhase::WriteArchive && !probe->checkpoint.exchange(true))
                    probe->watchdog.store(!probe->resume.try_acquire_for(std::chrono::seconds(1)));
            }});
            return;
        }
        if (probe->closeRequested == std::chrono::steady_clock::time_point{}) {
            if (probe->checkpoint.load()) {
                probe->closeRequested = std::chrono::steady_clock::now();
                probe->status = root_->error();
                window_->closeButtonPressed();
            } else if (!export_.joinable()) {
                quit(); // The test will report that the worker never reached the checkpoint.
            }
            return;
        }
        if (probe->ownerTurns == 3 || probe->watchdog.load())
            return;
        root_->frame();
        probe->status = root_->error();
        probe->showingFinishing = probe->showingFinishing && window_->isVisible() && window_->getPeer() == nullptr &&
                                 probe->status.starts_with("Finishing Collect and Export");
        if (++probe->ownerTurns == 3)
            probe->resume.release();
        else if (probe->ownerTurns == 1)
            window_->closeButtonPressed(); // A second Close during the same job must still defer.
    }
    void finishQuitExportProbe() {
        if (!quitExportProbe_)
            return;
        const auto &probe = *quitExportProbe_;
        const bool validZip = probe.zip.existsAsFile() && juce::ZipFile(probe.zip).getNumEntries() > 0;
        const bool passed = probe.ownerTurns == 3 && probe.showingFinishing && !probe.watchdog.load() && validZip;
        const double milliseconds = probe.closeRequested == std::chrono::steady_clock::time_point{} ? 0.0 :
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - probe.closeRequested).count();
        std::fprintf(stderr, "SC-420 %s: %d owner turns during export, finishing shown %s, watchdog %s, valid ZIP %s, %.1f ms from Close to shutdown\n",
                     passed ? "PASS" : "FAIL", probe.ownerTurns, probe.ownerTurns > 0 && probe.showingFinishing ? "yes" : "no",
                     probe.watchdog.load() ? "released worker" : "unused", validZip ? "yes" : "no", milliseconds);
        if (!passed) {
            std::fprintf(stderr, "SC-420 last owner status: %s\n", probe.status.c_str());
            setApplicationReturnValue(1);
        }
    }
    void runExportDropProbe() {
        const auto finish = [this](bool passed, const std::string &detail) {
            std::fprintf(stderr, "SC-377 Export %s: %s\n", passed ? "PASS" : "FAIL", detail.c_str());
            setApplicationReturnValue(passed ? 0 : 1);
            stopTimer();
            quit();
        };
        try {
            const auto source = pathFromUtf8(exportDropProbe_.getSiblingFile("Dropped.wav").getFullPathName().toStdString());
            {
                std::vector<float> samples(2400, .2f);
                audio::WavWriter writer(source, 48000, 1, audio::WavFormat::Pcm16);
                writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
            }
            std::string why;
            if (!settings_->set("editing.importOptions", std::string("never"), {}, why) ||
                !keepImportChoices(*settings_, ImportChoices{}, why)) {
                finish(false, why);
                return;
            }
            root_->frame();
            std::int64_t track = 0;
            for (const auto &candidate : root_->reader().tracks())
                if (candidate->kind == "audio") {
                    track = candidate->id;
                    break;
                }
            const auto clipsOnTrack = [&] { return root_->reader().findTrack(track)->clips.size(); };
            AudioImport captured;
            if (!track || !ProjectDocument::captureImport(document_->projectPath(), media::pathUtf8(source),
                                                           juce::Time::currentTimeMillis() * 1000, captured, why)) {
                finish(false, "could not capture the fixture: " + why);
                return;
            }
            AdiRootComponent::CaptureDone delivered;
            auto capture = std::exchange(root_->captureAudio, [&](std::vector<std::string>, AdiRootComponent::CaptureDone done) {
                delivered = std::move(done); // the read is ready, its owner callback has not run
                return true;
            });
            const auto before = clipsOnTrack();
            const bool dropped = root_->dropAudio(media::pathUtf8(source), track, 0, "Dropped");
            root_->captureAudio = std::move(capture);
            if (!dropped || !delivered || !root_->capturing()) {
                finish(false, "the plain drop did not hold its owner callback");
                return;
            }
            ExportChoices choices;
            choices.lengthTicks = textproj::kWhole;
            openExport(choices);
            if (!exportPage_ || exportWindow_->getPeer() || window_->getPeer()) {
                finish(false, "the Export options must open without a native peer");
                return;
            }
            const ExportPicker origin{installGeneration_, document_->store().path(), exportPage_};
            const auto accept = [&] { acceptExportDestination(exportPage_->choices(), exportDropProbe_, false, origin); };
            accept();
            const bool refused = !audioExport_ && !document_->exporting() && !render::currentHeavyJob() &&
                                 root_->error().find("import") != std::string::npos;
            const auto refusal = root_->error();
            delivered({{std::move(captured), {}}}, {});
            root_->frame();
            const bool landed = !root_->capturing() && clipsOnTrack() == before + 1;
            if (audioExport_) {
                requestAudioExportCancel();
                pollAudioExport();
            }
            bool retried = false;
            if (refused && landed) {
                accept();
                retried = audioExport_.has_value() && document_->exporting();
                requestAudioExportCancel();
                pollAudioExport();
            }
            finish(refused && landed && retried && !exportDropProbe_.existsAsFile(),
                   "pending admission refused " + std::string(refused ? "yes" : "no") +
                   ", first drop landed " + (landed ? "yes" : "no") +
                   ", admitted after landing " + (retried ? "yes" : "no") + ". " + refusal);
        } catch (const std::exception &e) {
            finish(false, e.what());
        }
    }
#if JUCE_WINDOWS
    // SC-506, SC-507. Only the isolated Windows fixture runs this walk.
    // Exercise the warning, options, file picker and render without a driver.
    enum class NativeStep { Start, Play, CancelQuestion, AcceptQuestion, Options, Restart, Pick, Render };
    NativeStep nativeStep_ = NativeStep::Start;
    std::int64_t nativeStream_ = 0;
    std::int64_t nativeStopPosition_ = 0;
    std::chrono::steady_clock::time_point nativeDeadline_;
    void advanceNativeExport() {
        const auto finish = [this](bool passed, const std::string &why) {
            std::fprintf(stderr, "SC-506 %s: %s\n", passed ? "PASS" : "FAIL", why.c_str());
            setApplicationReturnValue(passed ? 0 : 1);
            stopTimer();
            chooser_.reset();
            quit();
        };
        const auto block = [this] {
            float left[64]{}, right[64]{};
            float *out[]{left,right};
            engine::AudioIo io;
            io.frames = 64;
            io.out = out;
            io.numOut = 2;
            io.streamTimeSamples = nativeStream_;
            document_->process(io);
            nativeStream_ += io.frames;
        };
        try {
            const auto folder = document_->projectPath().parent_path();
            const auto output = folder / "native-export.wav";
            const auto now = std::chrono::steady_clock::now();
            auto &transport = document_->mailbox();
            if (nativeStep_==NativeStep::Start) {
                const auto source = folder / "source.wav";
                if (std::filesystem::exists(source) || std::filesystem::exists(output))
                    return finish(false,"expected fresh fixture paths");
                std::vector<float> hit(24000,.25f);
                audio::WavWriter writer(source,48000,1,audio::WavFormat::Pcm16);
                writer.write(hit.data(),static_cast<std::uint32_t>(hit.size()));
                writer.close();
                AudioImport imported;
                if (!document_->prepareImport(media::pathUtf8(source),juce::Time::currentTimeMillis()*1000,imported))
                    return finish(false,document_->error());
                auto clip = dropAudio(*document_->view().current(),4,0,"Test hit",imported);
                if (!clip.refusal.empty() || !document_->ops().submit(std::move(clip.ops)).ok || !document_->synchronise())
                    return finish(false,"could not place the fixture audio");
                document_->prepare(48000,64);
                if (!transport.post(TransportMailbox::Command::Play)) return finish(false,"could not request Play");
                nativeStep_ = NativeStep::Play;
                nativeDeadline_ = now+std::chrono::seconds(30);
                return;
            }
            if (now>=nativeDeadline_) return finish(false,chooser_ ? "native Save is still open" : "timed out awaiting playback or the render");
            ExportChoices initial;
            initial.lengthTicks = textproj::kWhole;
            const auto question = [] {
                return dynamic_cast<juce::AlertWindow *>(juce::Component::getCurrentlyModalComponent());
            };
            if (nativeStep_==NativeStep::Play || nativeStep_==NativeStep::CancelQuestion) {
                block();
                if (nativeStep_==NativeStep::Play && !transport.playing()) return;
                // JUCE removes a modal from the stack before disposing of its
                // window. Reissue Export only after Cancel has finished.
                if (question() || exportStopPrompt_) return;
                if (exportWindow_ || !transport.playing() || !transport.desiredPlaying())
                    return finish(false,"Cancel in the stop question changed playback or opened Export");
                openExport(initial);
                auto *prompt = question();
                if (!prompt || !prompt->getButton("OK") || !prompt->getButton("Cancel") ||
                    exportWindow_ || !transport.playing() || !transport.desiredPlaying())
                    return finish(false,"SC-507: Export must ask before stopping or showing its options");
                const auto before = transport.position();
                block();
                if (!transport.playing() || transport.position() != before + 64)
                    return finish(false,"playback did not advance behind the stop question");
                nativeStopPosition_ = transport.position();
                const bool cancel = nativeStep_==NativeStep::Play;
                nativeStep_ = cancel ? NativeStep::CancelQuestion : NativeStep::AcceptQuestion;
                prompt->triggerButtonClick(cancel ? "Cancel" : "OK");
                return;
            }
            if (nativeStep_==NativeStep::AcceptQuestion) {
                if (exportWindow_) return finish(false,"Export opened before Stop reached the audio thread");
                if (question() || exportStopPrompt_ || transport.desiredPlaying()) return;
                block();
                if (transport.playing() || transport.position() != nativeStopPosition_)
                    return finish(false,"OK did not stop playback in place");
                nativeStep_ = NativeStep::Options;
                return;
            }
            if (nativeStep_==NativeStep::Options) {
                if (!exportWindow_) return;
                if (!exportPage_ || !exportWindow_->isVisible() || !exportWindow_->getPeer() || transport.playing())
                    return finish(false,"the Export page did not open stopped");
                exportPage_->onCancel();
                block();
                if ((exportWindow_ && exportWindow_->isVisible()) || transport.playing() || transport.desiredPlaying() ||
                    transport.position() != nativeStopPosition_)
                    return finish(false,"Cancel on the Export page changed the stopped position or left the page open");
                if (!root_->command(AppCommands::PlayStop)) return finish(false,"Space after Cancel was refused");
                nativeStep_ = NativeStep::Restart;
                return;
            }
            if (nativeStep_==NativeStep::Restart) {
                block();
                if (!transport.playing()) return;
                // The first block after Space starts at the fixture's insert marker (zero).
                if (transport.position() != 64) return finish(false,"Space after Cancel did not start at the marker");
                if (!root_->command(AppCommands::Stop)) return finish(false,"Stop after Space was refused");
                block();
                openExport(initial);
                if (!exportPage_ || !exportWindow_ || !exportWindow_->getPeer() || !exportPage_->choose.isEnabled() ||
                    question())
                    return finish(false,"stopped playback did not open the native Export page directly");
                exportPage_->setDefaultDestination(output,folder);
                if (exportPage_->destinationChosen()) return finish(false,"fixture already had a destination");
                nativeStep_ = NativeStep::Pick;
                exportPage_->choose.onClick();
                if (!chooser_) return finish(false,"Choose did not open the file picker");
                return;
            }
            if (nativeStep_==NativeStep::Pick) {
                if (chooser_) return;
                if (!exportPage_->destinationChosen() ||
                    std::filesystem::weakly_canonical(exportPage_->destination()) != std::filesystem::weakly_canonical(output) ||
                    !exportPage_->exportButton.isEnabled() || std::filesystem::exists(output))
                    return finish(false,"native Save did not return the chosen destination to the page");
                exportPage_->exportButton.onClick();
                if (!audioExport_ || transport.playing() || transport.desiredPlaying())
                    return finish(false,"Export did not start the render from stopped playback");
                block();
                if (transport.playing() || !document_->exportReady())
                    return finish(false,"the transport did not settle before rendering");
                nativeStep_ = NativeStep::Render;
                nativeDeadline_ = now+std::chrono::seconds(40);
                return;
            }
            if (audioExport_) return;
            if (transport.playing() || document_->exporting() || exportPage_->state()!=ExportPage::State::Done ||
                !root_->status.showExportedFile.isVisible() || !std::filesystem::is_regular_file(output))
                return finish(false,"no completed export at the chosen file: "+root_->error());
            audio::WavReader wav(output);
            std::vector<float> samples(8192);
            if (wav.channels()!=2 || wav.frames()<wav.sampleRate()/2 || wav.read(samples.data(),4096)!=4096 ||
                !std::ranges::any_of(samples,[](float value) { return value>.02f; }))
                return finish(false,"the written WAV is short, silent or missing a channel");
            finish(true,"native Save returned to the page, playback stopped and the stereo WAV contains audio");
        } catch (const std::exception &e) { finish(false,e.what()); }
    }
#endif
    void runExportDoorsProbe() {
        int failed = 0;
        const auto check = [&](bool ok, std::string_view name) {
            std::fprintf(stderr, "Export admission %s: %.*s\n", ok ? "PASS" : "FAIL",
                         static_cast<int>(name.size()), name.data());
            if (!ok)
                ++failed;
        };
        ExportChoices choices;
        choices.lengthTicks = textproj::kWhole;
        const auto accept = [&] {
            if (!exportWindow_ || !exportWindow_->isVisible())
                openExport(choices);
            const ExportPicker picker{installGeneration_, document_->store().path(), exportPage_};
            acceptExportDestination(exportPage_->choices(), exportDoorsProbe_, false, picker);
        };
        const auto refused = [&](std::string_view reason) {
            return !audioExport_ && !document_->exporting() && !render::currentHeavyJob() &&
                   root_->error().find(reason) != std::string::npos;
        };
        const auto cancelAttempt = [&] {
            requestAudioExportCancel();
            pollAudioExport();
        };

        openExport(choices);
        if (!exportPage_ || exportWindow_->getPeer() || window_->getPeer()) {
            check(false, "the Export page must have no native peer");
        } else {
            // Exercise the same owner state a Save As chooser holds without launching a native dialog.
            chooser_ = std::make_unique<juce::FileChooser>("Save fixture", exportDoorsProbe_, "*.adi", false);
            accept();
            check(refused("dialog"), "an open Save dialog excludes Audio Export");
            cancelAttempt();
            chooser_.reset();

            std::vector<OpRequest> midiFixture(3);
            midiFixture[0].opType = "track.create";
            midiFixture[0].payload = {{"id", 815}, {"kind", "midi"}, {"name", "Chooser MIDI"}, {"index", 20}};
            midiFixture[1].opType = "clip.create";
            midiFixture[1].payload = {{"id", 816}, {"track", 815}, {"kind", "midi"},
                                      {"pos", 0}, {"length", textproj::kWhole}};
            midiFixture[2].opType = "note.insert";
            midiFixture[2].payload = {{"clip", 816}, {"note", 1}, {"start", 0},
                                      {"dur", textproj::kWhole / 2}, {"key", 60}};
            const bool preparedMidi = root_->submitEdits(std::move(midiFixture)) && document_->synchronise();
            root_->frame();
            root_->arrangement.geometry.selection.clip = 816;
            const bool midiChooser = preparedMidi && chooseMidiFile(true, false);
            accept();
            check(midiChooser && refused("dialog"), "an open Export MIDI Clip dialog excludes Audio Export");
            cancelAttempt();
            chooser_.reset();

            presetChooser_ = std::make_unique<juce::FileChooser>("Load Preset File", exportDoorsProbe_, "*.vstpreset");
            accept();
            check(refused("dialog"), "an open Load Preset File dialog excludes Audio Export");
            cancelAttempt();
            const bool concurrentMidi = preparedMidi && chooseMidiFile(true, false);
            check(!concurrentMidi && !chooser_,
                  "an open Load Preset File dialog excludes opening another native file chooser");
            chooser_.reset();
            presetChooser_.reset();

            {
                // A timed backup in flight gives way to the user's Audio Export: Export stops it, waits the
                // moment it takes to let go of the project file, and the backup is queued to run again.
                auto running = render::tryStartYieldingHeavyJob("Project backup");
                check(running != nullptr, "a timed backup takes the free heavy-job slot");
                backupLease_ = running;
                BackupRequest request{document_->store().path(), appliedSource(document_->store()), {}};
                backupJob_ = std::async(std::launch::async, [job = running, request]() mutable {
                    std::mutex mutex;
                    std::condition_variable_any wake;
                    std::unique_lock lock(mutex);
                    if (job)
                        (void)wake.wait(lock, job->stopToken(), [] { return false; });
                    const bool gaveWay = job && job->gaveWay();
                    job.reset();
                    return BackupJobResult{std::move(request), {false, "cancelled", {}}, {}, gaveWay};
                });
                running.reset();
                yieldProjectBackup();
                check(backupJob_.valid() &&
                          backupJob_.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready,
                      "Audio Export stops a timed backup in flight instead of waiting for it");
                pollProjectBackups();
                check(!backupJob_.valid() && pendingProjectBackups_.size() == 1,
                      "the backup that gave way to Export is queued to run again");
                pendingProjectBackups_.clear();
            }

            // The real archive worker waits at its first ZIP checkpoint until admission is tested.
            const auto archive = std::make_shared<QuitExportProbe>(exportDoorsProbe_.getSiblingFile("Held.zip"));
            collectAndExport(archive->zip, {{}, [archive](media::ArchiveProgress progress) {
                if (progress.phase == media::ArchivePhase::WriteArchive && !archive->checkpoint.exchange(true))
                    archive->watchdog.store(!archive->resume.try_acquire_for(std::chrono::seconds(3)));
            }});
            // Ten seconds bounds a hang, and the loop ends as soon as the worker is held. Two seconds failed
            // on a loaded machine: the worker had not yet reached its first ZIP checkpoint.
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (exportResult_.valid() && !archive->checkpoint.load() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            const bool held = archive->checkpoint.load();
            check(held, "Collect and Export is held in the archive worker");
            if (held) {
                auto competingRender = render::tryStartHeavyJob("Competing Render");
                check(!competingRender, "Collect and Export occupies the shared heavy-job slot");
                competingRender.reset();
                accept();
                check(!audioExport_ && !document_->exporting() &&
                          root_->error().find("Collect and Export") != std::string::npos,
                      "an active Collect and Export excludes Audio Export");
                cancelAttempt();
                finishQuit();
                saveCopy(exportDoorsProbe_.getSiblingFile("QuitCopy.adi"), false);
                const bool quitCopyStarted = projectSave_.has_value();
                stopProjectSave();
                const bool quitRefusedCommands = quitAfterExport_ && !quitCopyStarted &&
                    !applicationCommand(AppCommands::SaveDefaultSet) &&
                    !applicationCommand(AppCommands::CollectAllAndSave);
                quitAfterExport_ = false;
                check(quitRefusedCommands,
                      "quitting during Collect and Export refuses Save Copy, Save Default Set, and Collect All and Save");
            }
            archive->resume.release();
            if (exportResult_.valid()) {
                exportResult_.wait_for(std::chrono::seconds(10));
                quitAfterExport_ = true;
                projectSave_.emplace(PendingProjectSave{exportDoorsProbe_.getSiblingFile("Saving.adi"), SaveKind::as,
                                                        {}, {}, false, false, false, false});
                pollCollectAndExport();
                const bool deferredForSave = !export_.joinable() && !quitAfterExport_ && quitAfterProjectSave_ &&
                                             !closing_ && !quitPosted_;
                quitAfterProjectSave_ = false;
                collectAndExport(exportDoorsProbe_.getSiblingFile("DuringSave.zip"));
                const bool exportRefused = !export_.joinable() && !exportResult_.valid();
                if (exportResult_.valid()) {
                    exportResult_.wait_for(std::chrono::seconds(10));
                    pollCollectAndExport();
                }
                const bool collectAllRefused = !applicationCommand(AppCommands::CollectAllAndSave);
                projectSave_.reset();
                check(deferredForSave, "Collect and Export completion defers quit while Save As is still running");
                check(exportRefused && collectAllRefused,
                      "an active Save As excludes Collect and Export and Collect All and Save");
            }
            check(!export_.joinable(), "the held archive finishes after release");

            auto competingRender = render::tryStartHeavyJob("Competing Render");
            pendingProjectBackups_.push_back({document_->store().path(), appliedSource(document_->store()), {}});
            pollProjectBackups();
            check(competingRender && !backupJob_.valid() && pendingProjectBackups_.size() == 1,
                  "a shared render keeps a due timed backup queued");
            pendingProjectBackups_.clear();
            competingRender.reset();
            if (backupJob_.valid()) {
                backupJob_.wait();
                pollProjectBackups();
            }

            pendingProjectBackups_.push_back({document_->store().path(), appliedSource(document_->store()), {}});
            pollProjectBackups();
            const bool backupStarted = backupJob_.valid();
            const auto runningBackup = backupLease_.lock();
            auto usersJob = render::tryStartHeavyJob("Freeze Track");
            check(backupStarted && usersJob && render::currentHeavyJobLease().lock() == usersJob &&
                      (!runningBackup || runningBackup->stopToken().stop_requested()),
                  "a running timed backup gives the slot to the user's own job at once");
            if (backupJob_.valid()) {
                backupJob_.wait();
                pollProjectBackups();
            }
            check(!backupJob_.valid() && render::currentHeavyJobLease().lock() == usersJob,
                  "the backup does not start again while the user's job runs");
            usersJob.reset();
            pendingProjectBackups_.clear();

            const auto sample = exportDoorsProbe_.getSiblingFile("Audition.wav");
            const auto samplePath = pathFromUtf8(sample.getFullPathName().toStdString());
            {
                std::vector<float> samples(4800, .2f);
                audio::WavWriter wave(samplePath, 48000, 1, audio::WavFormat::Pcm16);
                wave.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
            }
            auditionSample(samplePath, 0.);
            const bool auditionRequested = samplePreview_.active();
            accept();
            check(audioExport_ && document_->exporting(), "Audio Export is admitted when the file jobs finish");
            if (audioExport_) {
                check(auditionRequested && !samplePreview_.active(), "Audio Export stops the Browser audition");
                samplePreview_.stop();
                auditionSample(samplePath, 0.);
                check(!samplePreview_.active(), "an audition cannot start during Audio Export");
                samplePreview_.stop();
                const auto newFolder = exportDoorsProbe_.getSiblingFile("Refused Song");
                const auto newSong = newFolder.getChildFile("Refused Song.adi");
                int folderAttempts = 0;
                saveAs(newSong, StoreFileCollision::Fail, nullptr,
                       [&](const std::filesystem::path &path, std::error_code &error) {
                           ++folderAttempts;
                           return std::filesystem::create_directory(path, error);
                       });
                check(folderAttempts == 0 && !newFolder.exists() && !projectSave_ &&
                          root_->error().find("export") != std::string::npos,
                      "Save As refuses before trying to create its destination folder");
                collectAndExport(exportDoorsProbe_.getSiblingFile("Refused.zip"));
                check(!export_.joinable(), "Audio Export refuses a new Collect and Export");
                pendingProjectBackups_.push_back({document_->store().path(), appliedSource(document_->store()), {}});
                pollProjectBackups();
                check(!backupJob_.valid() && pendingProjectBackups_.size() == 1,
                      "Audio Export keeps a due timed backup queued");
                pendingProjectBackups_.clear();
            }
            cancelAttempt();

            const auto existing = exportDoorsProbe_.getSiblingFile("Former.wav");
            const auto formerPath = pathFromUtf8(existing.getFullPathName().toStdString());
            if (existing.replaceWithText("previous export")) {
                const auto target = confirmExportDestination(formerPath);
                std::stop_source stop;
                stop.request_stop(); // Cancel arrives before the pending action reaches the owner.
                int trashCalls = 0;
                const auto move = [&] {
                    ++trashCalls;
                    return existing.moveFileTo(exportDoorsProbe_.getSiblingFile("Simulated Trash.wav"));
                };
                const bool moved = target.existing &&
                    moveConfirmedExportReplacement(formerPath, *target.existing, stop.get_token(), move);
                check(!moved && trashCalls == 0 && existing.loadFileAsString() == "previous export",
                      "Cancel before the owner action leaves the former export in place");
            } else {
                check(false, "the former output can be created");
            }

            {
                // SC-677: OneShot loaded as the Browser loads it, with Exclusive Arm on, arms the MIDI track,
                // which monitors on Auto; that does not grey Export. SC-689: an empty Drum Rack, as a song made
                // while the Browser offered it holds it, cannot play: it is named under "Before it starts" and
                // Export goes on. The export below renders both.
#if ADI_WITH_PD
                const bool oneShot = root_->loadBuiltin &&
                                     root_->loadBuiltin("org.adidaw.builtin.oneshot", DeviceLoadTarget{815, std::nullopt, false});
                const bool armed = document_->store().db().execAndGet(
                                       "SELECT record_armed=1 AND monitor_mode=2 FROM tracks WHERE id=815").getInt() == 1;
                check(oneShot && armed, "SC-677: OneShot from the Browser arms its MIDI track, monitoring on Auto");
#endif
                const bool rack = document_->insertBuiltin("org.adidaw.rack.drum", 2, std::nullopt);
                root_->frame();
                closeExport();
                openExport(choices);
                const auto said = [this](const std::string &line) {
                    return exportPage_ && std::ranges::find(exportPage_->notes(), line) != exportPage_->notes().end();
                };
                check(exportPage_ && exportPage_->refusals().empty() && exportAdmissionError(exportPage_->choices()).empty(),
                      "SC-677, SC-689: Export is not greyed by the armed MIDI track or the rack");
                check(rack && said("\"Drum Rack\" cannot play yet and is left out of the file, as it is in playback."),
                      "SC-689: the rack that cannot play is named under Before it starts");
            }

            {
                // SC-691: the arm the Arm button shows is the one Export counts. An audio track on Monitor Auto
                // with its input from the audio interface, armed in the song and clicked off, does not grey
                // Export. Unarmed in the song and armed only with the button, it greys Export, and the advanced
                // side leaves it out. Clicked off again for the export below.
                const auto audio = [this] {
                    for (const auto &track : document_->session().model().tracks)
                        if (track.kind == "audio") return track.id;
                    return std::int64_t{0};
                }();
                std::vector<OpRequest> fixture(3);
                fixture[0].opType = "track.setInput";
                fixture[0].payload = {{"id", audio}, {"input", "ext:mono:1"}};
                fixture[1].opType = "track.setMonitorMode";
                fixture[1].payload = {{"id", audio}, {"mode", 2}};
                fixture[2].opType = "track.setArm";
                fixture[2].payload = {{"id", audio}, {"armed", true}};
                const bool prepared = audio != 0 && root_->submitEdits(std::move(fixture)) && document_->synchronise();
                root_->frame();
                const auto shown = [this, audio] { return ::adi::ui::recordState(document_->recordStates(), audio).armed; };
                const bool clickedOff = prepared && shown() && root_->armTrack(audio, false) && document_->synchronise();
                root_->frame();
                closeExport();
                openExport(choices);
                check(clickedOff && !shown() && exportPage_ && exportAdmissionError(exportPage_->choices()).empty(),
                      "SC-691: an audio track armed in the song, clicked off with Arm, does not grey Export");
                const bool clickedOn = root_->armTrack(audio, false) && document_->synchronise();
                root_->frame();
                check(clickedOn && shown() && exportAdmissionError(exportPage_->choices()).find(" monitors live audio input.") != std::string::npos,
                      "SC-691: clicked on again, the track armed in the song greys Export");
                const bool clickedAgain = root_->armTrack(audio, false) && document_->synchronise();
                root_->frame();
                closeExport();
                openExport(choices);
                check(clickedAgain && !shown() && exportAdmissionError(exportPage_->choices()).empty(),
                      "SC-691: clicked off again, Export is not greyed");
                // Unarmed in the song, then armed only with the button: the Arm button's switch alone.
                const auto stored = [this, audio] {
                    return document_->store().db().execAndGet(
                               "SELECT record_armed FROM tracks WHERE id=" + std::to_string(audio)).getInt() != 0;
                };
                std::vector<OpRequest> unarm(1);
                unarm[0].opType = "track.setArm";
                unarm[0].payload = {{"id", audio}, {"armed", false}};
                const bool unarmed = root_->submitEdits(std::move(unarm)) && document_->synchronise();
                root_->frame();
                const bool buttonOn = unarmed && !shown() && !stored() && root_->armTrack(audio, false) &&
                                      document_->synchronise();
                root_->frame();
                closeExport();
                openExport(choices);
                const auto monitoring = [](const std::string &line) {
                    return line.find(" monitors live audio input.") != std::string::npos;
                };
                check(buttonOn && shown() && !stored() && exportPage_ && !exportPage_->exportButton.isEnabled() &&
                          std::ranges::any_of(exportPage_->refusals(), monitoring) &&
                          monitoring(exportAdmissionError(exportPage_->choices())),
                      "SC-691: an audio track armed only with the button greys Export, monitoring live input");
                const auto header = shownTrackName(root_->reader(), audio);
                const auto namedInput = [&](const std::string &line) {
                    return line.find(header + " monitors live audio input.") != std::string::npos;
                };
                check(!header.empty() && header != "# Audio" && exportPage_ &&
                          std::ranges::any_of(exportPage_->refusals(), namedInput),
                      "SC-697: Simple Export names the monitored track as its header shows it");
                if (exportPage_) {
                    // The advanced side leaves the track out by its name, for the same reason.
                    exportPage_->setAdvanced(true);
                    auto &side = exportPage_->advanced();
                    side.none.onClick();
                    const auto &lines = side.sourceList.lines();
                    for (std::size_t line = 0; line < lines.size(); ++line)
                        if (lines[line].id == audio)
                            side.sourceList.onToggle(line, true);
                    const auto advanced = exportPage_->choices();
                    const bool leftOut = std::ranges::any_of(exportPage_->notes(), [&](const std::string &note) {
                        return note.find(" is left out (") != std::string::npos && monitoring(note);
                    });
                    check(advanced.batch.advanced && advanced.batch.leftOut == std::vector<std::int64_t>{audio} && leftOut,
                          "SC-691: the advanced side leaves out the track armed only with the button");
                    check(std::ranges::any_of(exportPage_->notes(), namedInput),
                          "SC-697: Advanced Export names the monitored track in the reason for leaving it out");
                    exportPage_->setAdvanced(false);
                }
                const bool buttonOff = root_->armTrack(audio, false) && document_->synchronise();
                root_->frame();
                closeExport();
                openExport(choices);
                check(buttonOff && !shown() && !stored() && exportPage_ && exportPage_->refusals().empty() &&
                          exportAdmissionError(exportPage_->choices()).empty(),
                      "SC-691: clicked off, the track armed only with the button does not grey Export");

                // SC-700: Auto-arm on select "All", set as the Settings page sets it, arms the audio track when
                // it is selected. An arm that only follows the selection never refuses: neither the Simple page
                // nor the advanced side. Clicked off and armed with the button, it greys Export again.
                auto &prefs = commands_->writableSettings();
                const auto keptArm = prefs.get("record.autoArmOnSelect");
                std::string why;
                const bool allArm = prefs.set("record.autoArmOnSelect", std::string("all"), {}, why);
                commands_->reload();
                root_->arrangement.geometry.selection.track = audio;
                root_->publishSelection();
                document_->synchronise();
                root_->frame();
                closeExport();
                openExport(choices);
                check(allArm && shown() && !stored() && exportPage_ && exportPage_->refusals().empty() &&
                          exportPage_->exportButton.isEnabled() && exportAdmissionError(exportPage_->choices()).empty(),
                      "SC-700: the audio track armed by its selection does not grey the Simple page");
                if (exportPage_) {
                    exportPage_->setAdvanced(true);
                    auto &side = exportPage_->advanced();
                    side.none.onClick();
                    const auto &lines = side.sourceList.lines();
                    for (std::size_t line = 0; line < lines.size(); ++line)
                        if (lines[line].id == audio)
                            side.sourceList.onToggle(line, true);
                    const auto advanced = exportPage_->choices();
                    check(advanced.batch.advanced && advanced.batch.sources == std::vector<std::int64_t>{audio} &&
                              advanced.batch.leftOut.empty() && std::ranges::none_of(exportPage_->notes(), monitoring),
                          "SC-700: the advanced side keeps the audio track armed by its selection");
                    exportPage_->setAdvanced(false);
                }
                const bool selectionOff = root_->armTrack(audio, false) && document_->synchronise();
                root_->frame();
                const bool buttonArmed = selectionOff && !shown() && root_->armTrack(audio, false) &&
                                         document_->synchronise();
                root_->frame();
                closeExport();
                openExport(choices);
                check(buttonArmed && shown() && exportPage_ && !exportPage_->exportButton.isEnabled() &&
                          std::ranges::any_of(exportPage_->refusals(), monitoring),
                      "SC-700: the same track armed with the button greys Export, monitoring live input");
                const bool released = root_->armTrack(audio, false) && document_->synchronise();
                prefs.set("record.autoArmOnSelect", keptArm, {}, why);
                commands_->reload();
                root_->frame();
                closeExport();
                openExport(choices);
                check(released && !shown() && exportPage_ && exportPage_->refusals().empty(),
                      "SC-700: Auto-arm back as it was, the track unarmed for the export below");
            }

            accept();
            pollAudioExport();
            if (render_.joinable()) {
                // The worker and its publication finish while the owner still holds this turn.
                renderHost_->wait(renderDone_);
                const bool published = exportDoorsProbe_.existsAsFile();
                stopRender();
                check(published && exportDoorsProbe_.existsAsFile() &&
                          root_->status.showExportedFile.isVisible() &&
                          root_->error().find(exportDoorsProbe_.getFileName().toStdString()) != std::string::npos,
                      "stopping after publication settles reports the delivered file");
            } else {
                check(false, "the final Export fixture started its worker");
            }
            // SC-161: Save Live Set As Default Set writes files.startTemplate (including under a non-ASCII
            // User Library path), persists it to disk, and drives both File > New and the next launch.
            {
                const auto sandbox = exportDoorsProbe_.getParentDirectory();
                const auto userLib = sandbox.getChildFile(juce::String::fromUTF8("Lib Caf\xc3\xa9"));
                const auto projectsDir = sandbox.getChildFile("DefaultSetProjects");
                userLib.createDirectory();
                projectsDir.createDirectory();
                std::string why;
                const auto meta = [&](const char *key) -> std::string {
                    SQLite::Statement q(document_->store().db(), "SELECT value FROM adi_meta WHERE key = ?");
                    q.bind(1, key);
                    return q.executeStep() ? q.getColumn(0).getString() : std::string{};
                };
                const auto trackName = [&](std::int64_t tid) -> std::string {
                    const auto cur = document_->view().current();
                    const auto *t = cur ? cur->findTrack(tid) : nullptr;
                    return t ? t->name : std::string{};
                };
                const auto firstTrack = document_->view().current() && !document_->view().current()->tracks.empty()
                                            ? document_->view().current()->tracks.front()->id
                                            : std::int64_t{0};
                OpRequest rename;
                rename.opType = "track.rename";
                rename.payload = {{"id", firstTrack}, {"name", "Default Lead"}};
                const bool edited = firstTrack != 0 && document_->ops().submit(rename).ok && document_->synchronise();
                const auto sourceUuid = meta("project_uuid");
                const bool configured =
                    settings_->set("library.userLibrary", userLib.getFullPathName().toStdString(), {}, why) &&
                    settings_->set("files.projectsFolder", projectsDir.getFullPathName().toStdString(), {}, why) &&
                    settings_->set("files.openOnStart", "template", {}, why);
                const bool startedDefault = edited && configured && applicationCommand(AppCommands::SaveDefaultSet);
                const auto saveDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
                while (projectSave_ && std::chrono::steady_clock::now() < saveDeadline) {
                    document_->advanceSave();
                    updateProjectSave();
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                const auto expectedDefault = userLib.getChildFile("Templates").getChildFile("Default Set.adi");
                const auto expectedPath = expectedDefault.getFullPathName().toStdString();
                settings::AppSettings reloaded(appdata::App::Daw, settings_->file());
                const bool reloadedOk = reloaded.status() == settings::LoadStatus::Loaded;
                StoreError tplErr{};
                auto tplStore = expectedDefault.existsAsFile()
                                    ? Store::open(pathFromUtf8(expectedPath), tplErr, true)
                                    : nullptr;
                const bool marked =
                    tplStore && tplStore->db().execAndGet("SELECT value FROM adi_meta WHERE key='project_template'").getString() == "1";
                tplStore.reset();
                check(startedDefault && !projectSave_ && expectedDefault.existsAsFile() && marked &&
                          settings_->get("files.startTemplate") == expectedPath &&
                          reloadedOk && reloaded.get("files.startTemplate") == expectedPath,
                      "SC-161: Save as Default writes the marked Default Set and saves files.startTemplate");
                const bool openedNew = applicationCommand(AppCommands::NewProject);
                const auto newUuid = meta("project_uuid");
                check(openedNew && newUuid != sourceUuid && !History(document_->store()).canUndo() &&
                          trackName(firstTrack) == "Default Lead",
                      "SC-161: File > New starts a fresh Untitled song from the saved Default Set");
                // Next launch: construct a fresh AppSettings from disk and verify startupSong + openStartupProject({}).
                const auto nextStartup = startupSong(reloaded, {});
                openStartupProject({});
                const auto launchUuid = meta("project_uuid");
                check(reloadedOk && nextStartup.create && nextStartup.source == pathFromUtf8(expectedPath) &&
                          launchUuid != sourceUuid && launchUuid != newUuid &&
                          !History(document_->store()).canUndo() && trackName(firstTrack) == "Default Lead",
                      "SC-161: the next launch opens a fresh song from the persisted Default Set");
                expectedDefault.deleteFile();
                const bool openedFallback = applicationCommand(AppCommands::NewProject);
                check(openedFallback && trackName(firstTrack) != "Default Lead" && !History(document_->store()).canUndo(),
                      "SC-161: removing Default Set falls back cleanly to the built-in blank song");
            }
            check(!startAfterFirstOpen(), "reopening after recovery keeps the original startup services");
            // Restore a kept line, then advance the backup clock on its new connection.
            const auto reloadFile = exportDoorsProbe_.getSiblingFile("History.adi");
            std::string reloadError;
            auto reloadSong = ProjectDocument::open(pathFromUtf8(reloadFile.getFullPathName().toStdString()),
                                                    true, {}, reloadError);
            // Exercise the outgoing prompt without opening a native window.
            juce::Component promptParent;
            auto *pendingSnapshot = new juce::AlertWindow("Take Snapshot", {}, juce::MessageBoxIconType::NoIcon);
            promptParent.addChildComponent(pendingSnapshot);
            snapshotPrompt_ = pendingSnapshot;
            pendingSnapshot->enterModalState(false, nullptr, true);
            const bool hadSnapshotPrompt = snapshotPrompt_ != nullptr && snapshotPrompt_->isCurrentlyModal() &&
                                           snapshotPrompt_->getPeer() == nullptr;
            const bool openedHistory = reloadSong && install(reloadFile, false, std::move(reloadSong), projectPlugins_);
            check(hadSnapshotPrompt && snapshotPrompt_ == nullptr,
                  "installing another song dismisses an open Snapshot modal prompt from the outgoing song");
            if (snapshotPrompt_ != nullptr)
                delete snapshotPrompt_.getComponent();
            check(openedHistory, "open a named song for the history backup check");
            if (openedHistory) {
                const juce::ScopedValueSetter<bool> backups(probeBackups_, true);
                requestProjectBackup();
                const auto beforeReload = appliedSource(document_->store());
                const auto editName = [this](const char *name) {
                    OpRequest change;
                    change.opType = "project.setName";
                    change.payload = {{"name", name}};
                    return document_->ops().submit(change).ok && document_->synchronise();
                };
                const bool branched = editName("Kept") && document_->ops().undo().ok &&
                                      document_->synchronise() && editName("Current");
                const auto lines = History(document_->store()).branches();
                const auto kept = std::ranges::find_if(lines, [](const auto &line) { return line.keptRedoStateHash.has_value(); });
                check(branched && kept != lines.end(), "create a kept version on the named song");
                if (branched && kept != lines.end()) {
                    pendingHistoryReload_ = {installGeneration_, HistoryKeptRedoTarget{kept->id}};
                    reloadStoredHistory();
                    pendingProjectBackups_.clear();
                    const auto later = backup::Schedule::Clock::now() + backup::Schedule::interval;
                    queueProjectBackup(later);
                    check(document_ && !beforeReload.sameConnection(appliedSource(document_->store())) &&
                              pendingProjectBackups_.size() == 1 &&
                              pendingProjectBackups_.front().source.sameConnection(appliedSource(document_->store())) &&
                              backupSchedule_.due(later + backup::Schedule::interval),
                          "automatic backups follow the restored song and remain scheduled");
                    // Pin the old connection until install waits for the backup.
                    backup::Job pinned;
                    const bool prepared = document_ && !backupJob_.valid() &&
                        backup::prepare(document_->store(), juce::Time::currentTimeMillis() * 1000, pinned).ok;
                    check(prepared, "a timed backup can pin the restored song");
                    if (prepared) {
                        const auto nextFile = exportDoorsProbe_.getSiblingFile("AfterHistory.adi");
                        auto nextSong = ProjectDocument::open(pathFromUtf8(nextFile.getFullPathName().toStdString()),
                                                              true, {}, reloadError);
                        BackupRequest request{document_->store().path(), appliedSource(document_->store()), {}};
                        backupJob_ = std::async(std::launch::deferred, [job = std::move(pinned), request]() mutable {
                            job.file = StoreFileSave{};
                            return BackupJobResult{std::move(request), {false, "cancelled", {}}, {}, true};
                        });
                        const bool switched = nextSong && install(nextFile, false, std::move(nextSong), projectPlugins_);
                        check(switched && backupJob_.valid() &&
                                  backupJob_.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready,
                              "switching songs releases the backup reader before closing the old song");
                        yieldProjectBackup();
                        if (backupJob_.valid()) (void)backupJob_.get();
                    }
                    // Pin the current song in an import worker and a Color Cab worker until install waits for both.
                    const auto oldPath = document_->store().path();
                    const auto afterImportFile = exportDoorsProbe_.getSiblingFile("AfterImport.adi");
                    auto afterImportSong = ProjectDocument::open(
                        pathFromUtf8(afterImportFile.getFullPathName().toStdString()), true, {}, reloadError);
                    std::binary_semaphore readerOpened{0};
                    importStop_ = std::stop_source{};
                    import_ = std::thread([oldPath, &readerOpened, stop = importStop_.get_token()] {
                        StoreError readerErr{};
                        auto reader = Store::open(oldPath, readerErr, true);
                        std::unique_ptr<SQLite::Transaction> readLock;
                        try {
                            if (reader) {
                                readLock = std::make_unique<SQLite::Transaction>(reader->db(), SQLite::TransactionBehavior::DEFERRED);
                                (void)reader->db().execAndGet("SELECT COUNT(*) FROM project").getInt();
                            }
                        } catch (const std::exception &) {
                        }
                        readerOpened.release();
                        std::mutex mutex;
                        std::condition_variable_any wake;
                        std::unique_lock lock(mutex);
                        (void)wake.wait(lock, stop, [] { return false; });
                    });
                    readerOpened.acquire();
                    bool colorCabWaited = false;
                    colorCabEdit_.emplace(ColorCabEdit{
                        {},
                        std::async(std::launch::deferred, [&colorCabWaited] {
                            colorCabWaited = true;
                            return PreparedSampleAssignment{};
                        }),
                        {}, installGeneration_, 0, false});
                    const bool switchedImport =
                        afterImportSong && install(afterImportFile, false, std::move(afterImportSong), projectPlugins_);
                    const bool waitedBoth = switchedImport && !import_.joinable() && !colorCabEdit_ && colorCabWaited;
                    importStop_.request_stop();
                    if (import_.joinable())
                        import_.join();
                    if (colorCabEdit_) {
                        colorCabEdit_->result.wait();
                        colorCabEdit_.reset();
                    }
                    check(waitedBoth, "switching songs waits for import and sample-edit readers before closing the old song");
                }
            }
        }
        openExport(choices);
        const bool exportWasOpen = exportWindow_ != nullptr && exportPage_ != nullptr;
        chooserHistory_ = std::make_unique<CopyHistoryChoice>();
        presetChooser_ = std::make_unique<juce::FileChooser>("Load Preset File", exportDoorsProbe_, "*.vstpreset");
        (void)finishShutdown();
        check(exportWasOpen && !exportWindow_ && !exportPage_ && !chooserHistory_ && !presetChooser_ &&
                  !document_ && !root_ && exportAdmissionError(choices).empty(),
              "finishShutdown closes the Export window and open file choosers before document teardown");
        setApplicationReturnValue(failed == 0 ? 0 : 1);
        stopTimer();
        quit();
    }
    void runExportBatchProbe() {
        int failed = 0;
        const auto check = [&](bool ok, std::string_view test) {
            std::fprintf(stderr, "Batch MIDI admission %s: %.*s\n", ok ? "PASS" : "FAIL",
                         static_cast<int>(test.size()), test.data());
            if (!ok)
                ++failed;
            return ok;
        };
        const auto finish = [&] {
            setApplicationReturnValue(failed == 0 ? 0 : 1);
            stopTimer();
            quit();
        };
        constexpr std::int64_t outboard = 801, mutedMidi = 802, audioTrack = 803, hardwareRoute = 804;
        const Payload hardware{{"id", hardwareRoute}, {"srcKind", "track"}, {"src", outboard},
                               {"dstKind", "hw_out"}, {"dst", 0}, {"kind", "main"},
                               {"midiPort", "out:fixture"}, {"midiChannel", 1}};
        std::vector<OpRequest> setup;
        const auto add = [&](std::string op, Payload payload) {
            OpRequest request;
            request.opType = std::move(op);
            request.payload = std::move(payload);
            setup.push_back(std::move(request));
        };
        add("track.create", {{"id", outboard}, {"kind", "midi"}, {"name", "Outboard Synth"}, {"index", 20}});
        add("track.create", {{"id", mutedMidi}, {"kind", "midi"}, {"name", "Muted MIDI"}, {"index", 21}});
        add("track.create", {{"id", audioTrack}, {"kind", "audio"}, {"name", "Independent Audio"}, {"index", 22}});
        add("track.setMute", {{"id", mutedMidi}, {"muted", true}});
        // The local signal cannot reach Main through the muted track. Outboard still sends to hardware.
        add("routing.connect", {{"id", 805}, {"srcKind", "track"}, {"src", outboard}, {"dstKind", "track"},
                                {"dst", mutedMidi}, {"kind", "main"}});
        add("routing.connect", hardware);
        add("clip.create", {{"id", 806}, {"track", outboard}, {"kind", "midi"}, {"pos", 0}, {"length", textproj::kWhole}});
        add("note.insert", {{"clip", 806}, {"note", 1}, {"start", 0}, {"dur", textproj::kWhole / 2}, {"key", 60}});
        if (!check(root_->submitEdits(std::move(setup)) && document_->synchronise(), "the fixture edits land")) {
            std::fprintf(stderr, "%s\n", root_->error().c_str());
            finish();
            return;
        }
        root_->frame();
        const auto *track = root_->reader().findTrack(outboard);
        const auto named = [](const std::string &message) {
            return message.find("Outboard Synth") != std::string::npos && message.find("hardware") != std::string::npos;
        };
        ExportChoices initial;
        initial.lengthTicks = textproj::kWhole;
        const std::array outboardSource{render::Source{outboard, engine::OfflineTap::PostFader}};
        if (!check(track && track->midiOutput && named(render::offlineAdmissionError(document_->session().model(), outboardSource)),
                   "outboard MIDI directly requires real time")) {
            finish();
            return;
        }
        check(named(exportAdmissionError(initial)), "Main names outboard MIDI outside its local audio signal");
        const auto openPage = [&, this](std::int64_t selected, std::vector<std::int64_t> alsoSelected = {}) {
            closeExport();
            auto &selection = root_->arrangement.geometry.selection;
            selection.track = selected;
            selection.toTrack = 0;
            selection.picked = std::move(alsoSelected);
            openExport(initial);
            return check(exportPage_ && exportWindow_->getPeer() == nullptr && window_->getPeer() == nullptr,
                         "Export options are peerless");
        };
        const auto accept = [&, this](const ExportChoices &choices) {
            const ExportPicker picker{installGeneration_, document_->store().path(), exportPage_};
            acceptExportDestination(choices, exportBatchProbe_, true, picker);
        };
        const auto finalRefusal = [&](const ExportChoices &choices, std::string_view test) {
            accept(choices);
            check(!audioExport_ && !document_->exporting() && !render::currentHeavyJob() && named(root_->error()), test);
            if (audioExport_) {
                requestAudioExportCancel();
                pollAudioExport();
            }
        };
        if (openPage(audioTrack)) {
            exportPage_->renderedTrack.setSelectedId(2, juce::sendNotificationSync);
            const auto all = exportPage_->choices();
            check(all.tracks == ExportTracks::All && !all.stemTracks.empty() &&
                      std::find(all.stemTracks.begin(), all.stemTracks.end(), outboard) == all.stemTracks.end(),
                  "All schedules audio stems only");
            check(named(exportAdmissionError(all)), "All preflight names its MIDI-only hardware track");
            finalRefusal(all, "All final admission names the hardware track");
        }
        if (openPage(audioTrack, {outboard})) {
            exportPage_->renderedTrack.setSelectedId(3, juce::sendNotificationSync);
            const auto mixed = exportPage_->choices();
            check(mixed.tracks == ExportTracks::Selected && mixed.stemTracks == std::vector<std::int64_t>{audioTrack},
                  "mixed selection schedules only its audio stem");
            check(named(exportAdmissionError(mixed)), "mixed Selected preflight names its MIDI-only hardware track");
            finalRefusal(mixed, "mixed Selected final admission names the hardware track");
        }
        if (openPage(outboard)) {
            const bool enabled = exportPage_->renderedTrack.isItemEnabled(3);
            check(enabled, "Chosen hardware-only track enables Selected Tracks Only");
            exportPage_->renderedTrack.setSelectedId(3, juce::sendNotificationSync);
            check(enabled && exportPage_->choices().tracks == ExportTracks::Selected && exportPage_->choices().stemTracks.empty() &&
                      !exportPage_->exportButton.isEnabled() && std::any_of(exportPage_->refusals().begin(), exportPage_->refusals().end(), named) && !chooser_,
                  "hardware-only Selected names the reason before any chooser or PCM job");
        }
        if (openPage(audioTrack)) {
            exportPage_->renderedTrack.setSelectedId(3, juce::sendNotificationSync);
            const auto audio = exportPage_->choices();
            check(audio.tracks == ExportTracks::Selected && audio.stemTracks == std::vector<std::int64_t>{audioTrack} &&
                      exportAdmissionError(audio).empty() && exportPage_->exportButton.isEnabled(),
                  "independent audio-only Selected stays eligible");
        }
        if (openPage(audioTrack, {outboard})) {
            // Sheet 2: on the advanced side a track that needs real time is left out by its name, its files with
            // it, and the rest is admitted; the owner's admission is asked only of what is rendered.
            exportPage_->setAdvanced(true);
            auto &side = exportPage_->advanced();
            side.none.onClick();
            const auto &lines = side.sourceList.lines();
            for (std::size_t line = 0; line < lines.size(); ++line)
                if (lines[line].id == outboard || lines[line].id == audioTrack)
                    side.sourceList.onToggle(line, true);
            const auto advanced = exportPage_->choices();
            const auto sources = exportSources(advanced);
            const bool namedOut = std::any_of(exportPage_->notes().begin(), exportPage_->notes().end(), [](const std::string &note) {
                return note.find("Outboard Synth is left out") != std::string::npos && note.find("hardware") != std::string::npos;
            });
            check(advanced.batch.advanced && advanced.batch.leftOut == std::vector<std::int64_t>{outboard} && namedOut &&
                      sources.size() == 1 && sources.front().trackId == audioTrack && exportAdmissionError(advanced).empty() &&
                      exportPage_->exportButton.isEnabled() && exportPage_->exportButton.getButtonText() == "Export 1 file",
                  "the advanced side leaves the hardware track out by name and admits the rest");
            exportPage_->setAdvanced(false);
        }
        if (check(root_->submitEdit("routing.disconnect", {{"id", hardwareRoute}}, "Disconnect hardware") && document_->synchronise(),
                  "the route can be absent when the Export choices are made") && openPage(audioTrack, {outboard})) {
            exportPage_->renderedTrack.setSelectedId(3, juce::sendNotificationSync);
            const auto chosen = exportPage_->choices();
            if (check(exportPage_->exportButton.isEnabled() && exportAdmissionError(chosen).empty() &&
                          root_->submitEdit("routing.connect", hardware, "Connect hardware") && document_->synchronise(),
                      "the route changes after choices leave the Export page"))
                finalRefusal(chosen, "final admission rechecks a new hardware route in the original batch");
        }
        check(!chooser_ && !exportBatchProbe_.existsAsFile(), "the probe never opens a chooser or delivers audio");
        finish();
    }
    bool chooseMidiFile(bool exporting, bool showDialog = true) {
        if (chooser_ || presetChooser_ || !document_ || !root_ || projectOpen_ || projectSave_ || installingDocument_ ||
            quitPending())
            return false;
        const auto current = juce::File(juce::String::fromUTF8(reinterpret_cast<const char *>(
            document_->store().path().u8string().c_str())));
        juce::File suggested = current.getParentDirectory();
        interchange::smf::Bytes bytes;
        if (exporting) {
            const auto clip = root_->midiClipForExport();
            std::string error;
            bytes = interchange::encodeMidiClipFile(document_->store(), clip, error);
            if (bytes.empty()) {
                root_->say(error);
                return false;
            }
            const auto details = engine::readClipDetails(document_->store(), clip, false);
            const auto name = details.clip && !details.clip->name.empty()
                ? juce::File::createLegalFileName(juce::String::fromUTF8(details.clip->name.c_str()))
                : juce::String("MIDI Clip");
            suggested = suggested.getChildFile(name + ".mid");
        }
        const auto &selection = root_->arrangement.geometry.selection;
        const auto snapshot = document_->view().current();
        const auto *track = snapshot ? snapshot->findTrack(selection.track) : nullptr;
        const auto destination = track != nullptr && isMidiTrack(*track) ? track->id : 0;
        const auto position = selection.insert;
        const juce::Component::SafePointer<AdiRootComponent> root(root_);
        chooser_ = std::make_unique<juce::FileChooser>(exporting ? "Export MIDI Clip" : "Import MIDI File",
                                                      suggested, exporting ? "*.mid" : kMidiImportFilePatterns);
        if (!showDialog)
            return true;
        const auto mode = exporting ? juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting
                                    : juce::FileBrowserComponent::openMode;
        chooser_->launchAsync(mode | juce::FileBrowserComponent::canSelectFiles,
            [this, root, exporting, bytes = std::move(bytes), destination, position](const juce::FileChooser &chosen) {
                const auto file = chosen.getResult();
                if (root != nullptr && file != juce::File{}) {
                    if (exporting) {
                        const auto target = withExtension(file, "mid");
                        if (target != file && target.exists()) {
                            root->say("Select the existing .mid file to confirm replacement.");
                        } else {
                            const bool saved = target.replaceWithData(bytes.data(), bytes.size());
                            root->say(saved ? ("Exported " + target.getFileName()).toStdString()
                                            : "The MIDI file could not be saved.");
                        }
                    } else {
                        root->dropMidiFiles({{file.getFullPathName().toStdString(), file.getFileNameWithoutExtension().toStdString()}},
                                            destination, position, false);
                    }
                }
                juce::MessageManager::callAsync([this] {
                    if (juce::JUCEApplicationBase::getInstance() == this)
                        chooser_.reset();
                });
            });
        return true;
    }
    void showAbout() {
        juce::String notices;
        for (int index = 0; index < AdiAppResources::namedResourceListSize; ++index) {
            const auto *name = AdiAppResources::namedResourceList[index];
            int length = 0;
            const auto *contents = AdiAppResources::getNamedResource(name, length);
            if (contents == nullptr || contents == AdiAppResources::program_png)
                continue;
            notices << juce::String::fromUTF8(contents, length).trimEnd() << "\n\n";
        }
        auto text = std::make_unique<juce::TextEditor>();
        text->setMultiLine(true, true);
        text->setReadOnly(true);
        text->setText(notices, false);
        text->setCaretPosition(0);
        text->setSize(650, 490);
        juce::DialogWindow::LaunchOptions options;
        options.dialogTitle = "About ADI " + getApplicationVersion();
        options.componentToCentreAround = window_.get();
        options.associatedComponent = window_.get();
        options.content.setOwned(text.release());
        options.escapeKeyTriggersCloseButton = true;
        options.useNativeTitleBar = true;
        options.resizable = true;
        options.launchAsync();
    }
    bool showProjectMedia() {
        if (!document_ || !floating_)
            return false;
        constexpr auto key = "Project Files";
        try {
            auto inventory = captureProjectMedia(document_->store());
            if (auto *panel = dynamic_cast<ProjectMediaPanel *>(floating_->content(key))) {
                panel->scan(std::move(inventory));
                floating_->show(key, true);
                return true;
            }
            auto panel = std::make_unique<ProjectMediaPanel>(!document_->store().readOnly());
            const auto view = juce::Component::SafePointer<ProjectMediaPanel>(panel.get());
            panel->locateFile = [this, view](const ProjectMediaFile &file) {
                return chooseMediaFile(file.name, [this, id = file.id, hash = file.hash](const std::filesystem::path &path) {
                    return document_->relinkMediaFile(id, hash, path);
                }, view);
            };
            panel->scan(std::move(inventory));
            return floating_->openView(key, 0, std::move(panel), {}, true, key, true);
        } catch (const std::exception &exception) {
            root_->say(exception.what());
            return false;
        }
    }
    void locateMissingSample(std::int64_t clip) {
        if (chooser_ || presetChooser_ || !document_ || !root_)
            return;
        auto target = document_->clipRelinkTarget(clip);
        if (!target) {
            root_->say("The clip no longer has a sample to locate.");
            return;
        }
        const auto name = target->originalName;
        (void)chooseMediaFile(name, [this, target = std::move(*target)](const std::filesystem::path &path) {
            return document_->relinkClipMedia(target, path);
        });
    }
    bool chooseMediaFile(const std::string &name, std::function<bool(const std::filesystem::path &)> relink,
                         juce::Component::SafePointer<ProjectMediaPanel> panel = {}) {
        if (chooser_ || presetChooser_ || !document_ || !root_ || projectSave_ || projectOpen_ || installingDocument_ ||
            quitPending())
            return false;
        if (document_->store().readOnly()) {
            root_->say("This project is read-only.");
            return false;
        }
        const auto owner = juce::Component::SafePointer<AdiRootComponent>(root_);
        const auto project = document_->store().path();
        const auto folder = juce::File(juce::String(media::pathUtf8(media::projectFolder(document_->store()))));
        const auto title = name.empty() ? juce::String("Locate Missing Sample")
                                        : "Locate " + juce::String::fromUTF8(name.c_str());
        chooser_ = std::make_unique<juce::FileChooser>(title, folder, "*");
        chooser_->launchAsync(juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::openMode,
                              [this, owner, panel, project, relink = std::move(relink)](const juce::FileChooser &chooser) {
            const auto file = chooser.getResult();
            if (owner && root_ == owner.getComponent() && document_ && document_->store().path() == project &&
                file != juce::File{}) {
                try {
                    const bool ok = relink(media::pathFromUtf8(file.getFullPathName().toStdString()));
                    const auto message = ok ? "Sample relinked." : document_->error();
                    owner->say(message);
                    if (panel) {
                        if (ok) panel->scan(captureProjectMedia(document_->store()));
                        else panel->showStatus(message);
                    }
                } catch (const std::exception &exception) {
                    owner->say(exception.what());
                    if (panel) panel->showStatus(exception.what());
                }
            }
            juce::MessageManager::callAsync([this] {
                if (juce::JUCEApplicationBase::getInstance() == this)
                    chooser_.reset();
            });
        });
        return true;
    }
    bool applicationCommand(int id) {
        if (audioExport_ && id != AppCommands::Quit)
            return false;
        if (id == AppCommands::AudioEngine) {
            // SC-385: Live's audio engine switch. Off closes the device, freeing the interface for another
            // program (or stopping a howl); on opens it again as the settings name it.
            if (noAudio_ || !document_)
                return false;
            audioEngineOff_ = !audioEngineOff_;
            if (audioEngineOff_) {
                detachAudio();
                if (root_)
                    root_->say("The audio engine is off: the audio interface is free. Ctrl+Alt+Shift+E turns it on.");
            } else {
                attachAudio();
                if (root_ && manager_.getCurrentAudioDevice() != nullptr)
                    root_->say("The audio engine is on.");
            }
            return true;
        }
        if (id == AppCommands::ManageProjectFiles)
            return showProjectMedia();
        if (id == AppCommands::ImportMidiFile || id == AppCommands::ExportMidiClip)
            return chooseMidiFile(id == AppCommands::ExportMidiClip);
        if (id == AppCommands::Quit) {
            systemRequestedQuit();
            return true;
        }
        if (id == AppCommands::About) {
            showAbout();
            return true;
        }
        const bool quitting = quitPending();
        const bool firstSave = root_ && root_->needsFirstSave;
        if (id == AppCommands::TakeSnapshot && !firstSave && document_ && !document_->store().readOnly()) {
            if (projectOpen_ || projectSave_ || installingDocument_ || quitting)
                return false;
            promptSnapshot();
            return true;
        }
        const int templateCommand = id == AppCommands::SaveTemplate || id == AppCommands::SaveDefaultSet ? id : 0;
        if (templateCommand || id == AppCommands::SaveAs || id == AppCommands::TakeSnapshot) {
            if (chooser_ || presetChooser_ || replaceProjectPrompt_ || !document_ || projectOpen_ || projectSave_ ||
                installingDocument_ || quitting)
                return false;
            const auto current = juce::File(juce::String::fromUTF8(reinterpret_cast<const char *>(
                document_->store().path().u8string().c_str())));
            const auto containingFolder = current.getParentDirectory();
            // A named variation starts beside the song folder. First save starts in Projects.
            auto suggested = current;
            if (firstSave)
                suggested = projectsFolder(*settings_).getChildFile(current.getFileName());
            else if (containingFolder == containingFolder.getSiblingFile(current.getFileNameWithoutExtension()))
                suggested = containingFolder.getSiblingFile(current.getFileName());
            if (templateCommand) {
                const auto library = userLibraryPath();
                if (library.empty()) {
                    report("Choose a User Library folder first.");
                    return true;
                }
                const auto folder = juce::File(juce::String::fromUTF8(media::pathUtf8(library / "Templates").c_str()));
                if (const auto made = folder.createDirectory(); made.failed()) {
                    report(made.getErrorMessage().toStdString());
                    return true;
                }
                if (id == AppCommands::SaveDefaultSet) {
                    requestSaveAs(folder.getChildFile("Default Set.adi"), id);
                    return true;
                }
                suggested = folder.getChildFile(current.getFileName());
            }
            const auto generation = installGeneration_;
            // The app confirms the resolved destination after the file chooser closes.
            chooser_ = std::make_unique<juce::FileChooser>(templateCommand ? "Save Live Set As Template" :
                                                           firstSave ? "Save ADI project" : "Save ADI project as",
                                                           suggested, "*.adi", false);
            chooser_->launchAsync(juce::FileBrowserComponent::saveMode |
                                      juce::FileBrowserComponent::canSelectFiles,
                                  [this, generation, templateCommand, suggested](const juce::FileChooser &chooser) {
                                      const auto file = chooser.getResult();
                                      juce::MessageManager::callAsync([this, file, generation, templateCommand, suggested] {
                                          if (juce::JUCEApplicationBase::getInstance() == this) {
                                              chooser_.reset();
                                              if (file == juce::File{} || generation != installGeneration_) return;
                                              if (templateCommand && file.getParentDirectory() != suggested.getParentDirectory()) {
                                                  report("Save the template in the User Library's Templates folder.");
                                                  return;
                                              }
                                              requestSaveAs(withAdiExtension(file), templateCommand);
                                          }
                                      });
                                  });
            return true;
        }
        // Live's Save a Copy (manual 5.4.1): a save chooser, then the copy; the open project and
        // its window stay as they are (`Store::saveCopy`, N30).
        if (id == AppCommands::SaveCopy || id == AppCommands::CollectAndExport) {
            const bool zip = id == AppCommands::CollectAndExport;
            if (chooser_ || presetChooser_ || !document_ || projectOpen_ || projectSave_ || installingDocument_ || quitting)
                return false;
            const auto current = juce::File(juce::String::fromUTF8(reinterpret_cast<const char *>(
                document_->store().path().u8string().c_str())));
            chooserHistory_ = std::make_unique<CopyHistoryChoice>();
            chooser_ = std::make_unique<juce::FileChooser>(
                zip ? "Collect and export ADI project as" : "Save a copy of the ADI project as",
                // Live suggests "<name> Copy" beside the song (SC-667), so Enter makes the copy.
                zip ? current.withFileExtension("zip")
                    : current.getSiblingFile(current.getFileNameWithoutExtension() + " Copy.adi"),
                zip ? "*.zip" : "*.adi",
                false, false, window_.get());
            const auto generation = installGeneration_;
            chooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                                  [this, zip, generation](const juce::FileChooser &chooser) {
                                      const auto file = chooser.getResult();
                                      if (file != juce::File{} && generation == installGeneration_) {
                                          const bool keepUndoHistory = chooserHistory_->keepUndoHistory();
                                          if (zip)
                                              collectAndExport(withExtension(file, "zip"), {}, keepUndoHistory);
                                          else
                                              saveCopy(withAdiExtension(file), keepUndoHistory);
                                      }
                                      juce::MessageManager::callAsync([this] {
                                          if (juce::JUCEApplicationBase::getInstance() == this) {
                                              chooser_.reset();
                                              chooserHistory_.reset();
                                          }
                                      });
                                  }, chooserHistory_.get());
            return true;
        }
        // Live's Collect All and Save (manual 5.7): the outside media copied into `audio/`; the
        // store collects every location, where Live's dialog lets one choose (window log, A4).
        if (id == AppCommands::CollectAllAndSave) {
            if (!document_ || !root_ || projectOpen_ || projectSave_ || installingDocument_ || quitting)
                return false;
            if (!document_->collectAllAndSave()) {
                root_->say(document_->error());
                return false;
            }
            // The files' places changed without an edit: the Browser's Current Project reads them again.
            projectLibrary_.invalidate();
            root_->say(withWarning("Collected every file the project uses into its audio folder.",
                                              document_->warning()));
            return true;
        }
        // The Mix View in a window of its own, or docked back (ADR-0209 d11); F4 while it opens
        // in a window opens or closes that window.
        if (id == AppCommands::DetachMixView)
            return detachMixView(*floating_, *root_, !root_->state().mixViewDetached);
        if (id == AppCommands::ToggleMixView)
            return toggleMixViewWindow(*floating_, *root_);
        if (id == AppCommands::UndoHistory) {
            if (!root_)
                return false;
            historyWindow_ = &root_->undoHistory;
            root_->showUndoHistory();
            return true;
        }
        if (id == AppCommands::Settings) {
            // Live's Settings window (ADR-0203 d11): its Audio page holds the device
            // chooser of STEP-7-PLAN §3.0, unless this run has no audio device.
            if (!settingsWindow_) {
                std::function<std::unique_ptr<juce::Component>()> devices;
                // The smoke shows the page over an unopened device manager.
                if (!noAudio_ || smokeSettings_)
                    devices = [this]() -> std::unique_ptr<juce::Component> {
                        auto page = std::make_unique<AudioDevicePage>(manager_, *settings_);
                        page->onOutputConfig = [this](const settings::ChannelConfig &edited) {
                            const auto song = root_ ? root_->current() : nullptr;
                            if (song && std::ranges::any_of(song->tracks, [&](const auto &track) {
                                    return track && disablesTrackOutput(track->outputRef, audioOutputs_,
                                                                        monoAudioOutputs_, edited);
                                }))
                                report("This change will disable active track routings. To view and modify track "
                                       "routings, choose In/Out from the View menu.");
                        };
                        page->onSetupChanged = [this](bool applied, bool deviceChanged) {
                            if (deviceChanged) {
                                returnedDeviceGuard_.clear();
                                if (manager_.getCurrentAudioDevice()) {
                                    // A delayed device notification must match the setup the page actually chose.
                                    userDeviceChoice_ = manager_.getAudioDeviceSetup();
                                    systemRecordingInput_ = false;
                                }
                            }
                            if (applied && audioEngineOff_ && !bridge_ && manager_.getCurrentAudioDevice() != nullptr) {
                                audioEngineOff_ = false;
                                if (root_) {
                                    root_->status.setAudioDeviceProblem({});
                                    root_->say("The audio engine is on.");
                                }
                                attachAudioCallback(manager_.getAudioDeviceSetup().bufferSize);
                                return;
                            }
                            if (applied) {
                                if (!manager_.getCurrentAudioDevice() && document_)
                                    document_->stopDetachedTransport();
                                if (bridge_)
                                    bridge_->acknowledgeDeviceSetup();
                                if (root_)
                                    root_->status.setAudioDeviceProblem({});
                            }
                            applyInputChannels();
                        };
                        return page;
                    };
                settingsWindow_ = std::make_unique<SettingsWindow>(*settings_, std::move(devices), window_.get());
                // A change applies at once: the commands re-read what they keep of the
                // settings, and every open window follows at its next frame.
                // Live's Rescan on the Plug-Ins page (DF-W34): a Refresh discovery, in the background.
                if (catalogue_) {
                    // SC-651: Cancel stops the scan; the page shows it while one runs.
                    settingsWindow_->panel().onCancelPluginScan = [this] {
                        if (catalogue_)
                            catalogue_->cancel();
                    };
                    settingsWindow_->panel().onRescanPlugins = [this] {
                        if (!catalogue_)
                            return std::string();
                        discover(DiscoveryMode::Refresh);
                        // Started, queued behind the running job, or refused (said, with why).
                        return catalogue_->state().phase == PluginScan::Phase::Scanning
                                   ? std::string()
                                   : pluginScanStatus(catalogue_->state());
                    };
                    settingsWindow_->panel().setPluginScanning(catalogue_->running());
                }
                // Live's MIDI Ports table on the Tempo & MIDI page (SRF-05).
                if (midiPorts_)
                    settingsWindow_->panel().midiPorts = [this]() -> std::unique_ptr<juce::Component> {
                        return std::make_unique<MidiPortsTable>(*midiPorts_, *settings_);
                    };
                // The Shortcuts page's key editor on the application's commands (WIN-04).
                settingsWindow_->panel().shortcutKeys = [this]() -> std::unique_ptr<juce::Component> {
                    return std::make_unique<ShortcutsPage>(*commands_);
                };
                settingsWindow_->panel().onChange = [this] {
                    applyWindowRenderer();
                    refreshDiagnosticLog();
                    commands_->reload();
                    syncControlHost();
                    // The Audio page's Delay Compensation row is the Options menu's switch.
                    if (root_ && root_->applyDelayCompensation)
                        root_->applyDelayCompensation(commands_->delayCompensation());
                    // The Tempo & MIDI page's Chase MIDI Notes row is the Options menu's switch (SC-232).
                    if (document_) {
                        document_->setChaseMidiNotes(commands_->chaseMidiNotes());
                        document_->setChaseMidiControllers(commands_->chaseMidiControllers());
                        document_->setChaseMidiPitchBend(commands_->chaseMidiPitchBend());
                        document_->setChaseMidiProgramChange(commands_->chaseMidiProgramChange());
                    }
                    if (document_)
                        document_->setAutomationArmed(commands_->automationArmed());
                    if (document_)
                        document_->configureFreezeTail(settings_->get("devices.freezeTailSeconds").get<double>());
                    refreshDevicePresets();
                    pluginSourcesChanged();
                    startLibrary();
                    refreshCacheLimits();
                    refreshTestTone();
                    // The MIDI Ports' switches open or close inputs: after the row's commit has unwound.
                    juce::MessageManager::callAsync([this] {
                        if (juce::JUCEApplicationBase::getInstance() == this && midiPorts_)
                            midiPorts_->refresh();
                    });
                };
                settingsWindow_->panel().canRestoreAudioDefaults = [this](std::string &why) {
                    if (audioExport_ || (document_ && (document_->recording() || document_->landingTake()))) {
                        why = "Stop recording or export before restoring Audio defaults.";
                        report(why);
                        return false;
                    }
                    return true;
                };
                settingsWindow_->panel().onRestoreAudioDefaults = [this] {
                    if (noAudio_)
                        return;
                    holdingDevice_ = false;
                    systemRecordingInput_ = true;
                    if (root_)
                        root_->status.setAudioDeviceProblem({});
                    if (audioEngineOff_) {
                        selectPlatformAudioDriver();
                        return;
                    }
                    detachAudio();
                    attachAudio();
                };
            }
            // A test launch's Settings window (--smoke-settings) shows without the foreground too (WTS-01).
            settingsWindow_->quiet = testLaunch();
            settingsWindow_->setVisible(true);
            if (!settingsWindow_->quiet)
                settingsWindow_->toFront(true);
            return true;
        }
        // Live's New Live Set (manual 5.4.1): the next untitled project opens at once, as at launch, with
        // no chooser; Save As names and places it (walk-A A3).
        if (id == AppCommands::OpenBackup) {
            if (testLaunch() || !document_ || chooser_ || presetChooser_ || projectOpen_ || projectSave_ ||
                installingDocument_ || quitting || restoreJob_.valid())
                return false;
            if (root_ && !root_->needsFirstSave && chooseProjectBackup(document_->store().path()))
                return true;
            return browseProjectBackup();
        }
        if (id != AppCommands::NewProject && id != AppCommands::OpenProject)
            return false;
        if (chooser_ || presetChooser_ || projectOpen_ || projectSave_ || installingDocument_ || quitting)
            return false;
        if (id == AppCommands::NewProject) {
            openProject({}, true);
            return true;
        }
        chooser_ = std::make_unique<juce::FileChooser>("Open ADI project", projectsFolder(*settings_), "*.adi");
        const int flags = juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::openMode;
        chooser_->launchAsync(flags, [this](const juce::FileChooser &chooser) {
            if (const auto file = chooser.getResult();
                file != juce::File{} && !quitPending())
                openProject(file, false);
            // Do not destroy the chooser while its completion callback is on the stack.
            juce::MessageManager::callAsync([this] {
                if (juce::JUCEApplicationBase::getInstance() == this)
                    chooser_.reset();
            });
        });
        return true;
    }
    // The granted input bits resolve saved physical channel choices to the callback's packed order.
    void applyInputChannels() {
        if (!document_)
            return;
        // Consume the pending restart flag before reading the physical grant and publishing masks
        // so a concurrent driver restart cannot have its new flag dropped after we finish writing.
        if (bridge_)
            (void)bridge_->takeOutputConfigNeeded();
        document_->setExternalAudioInputs(readExternalAudioInputs(manager_, *settings_));
        const auto outputs = bridge_ ? bridge_->physicalOutputChannels() : std::nullopt;
        if (outputs)
            audioOutputs_ = readExternalAudioOutputs(manager_, *settings_, *outputs, monoAudioOutputs_);
        else {
            audioOutputs_.clear();
            monoAudioOutputs_.clear();
        }
        if (bridge_) {
            std::uint64_t pairs = 0;
            for (const auto &pair : audioOutputs_)
                pairs |= std::uint64_t{1} << pair.first;
            bridge_->setTrackStereoPairs(pairs);
            std::uint64_t singles = 0;
            for (const auto &mono : monoAudioOutputs_)
                singles |= std::uint64_t{1} << mono.first;
            bridge_->setMonoOutputs(singles);
        }
        if (root_) {
            root_->mixer.repaint();
            root_->mixerView.repaint();
        }
    }
    void changeListenerCallback(juce::ChangeBroadcaster *) override {
        if (!settings_ || noAudio_ || reloadingHistory_ || audioEngineOff_ || backgroundAudio_.released)
            return;
        applyInputChannels(); // a device with other inputs, or none
        const auto setup = manager_.getAudioDeviceSetup();
        const bool hasDevice = manager_.getCurrentAudioDevice() != nullptr;
        const bool inputPermitted = audioInputPermission() == AudioInputPermission::granted;
        // SC-378: an interface unplugged opens the system's device in its place, and plugged back nothing
        // returned to it, the system's device saved over the user's choice. The choice is kept: while its
        // device is missing nothing is saved over it and the Status Bar says what plays; when it is back,
        // it is reopened. A change made on the Audio page is the user's, and saved as before.
        {
            settings::DeviceWatch watch;
            const auto choice = std::exchange(userDeviceChoice_, std::nullopt);
            watch.userChose = choice && hasDevice && *choice == setup;
            watch.chosenOutput = settings_->get("audio.outputDevice").get<std::string>();
            if (watch.chosenOutput == kNoOutputDevice)
                watch.chosenOutput.clear();
            watch.chosenInput = settings_->get("audio.inputDevice").get<std::string>();
            if (!inputPermitted || watch.chosenInput == kNoInputDevice)
                watch.chosenInput.clear(); // SC-383: No Device holds nothing to come back to
            if (hasDevice) {
                watch.openOutput = setup.outputDeviceName.toStdString();
                watch.openInput = setup.inputDeviceName.toStdString();
            }
            if (auto *kind = manager_.getCurrentDeviceTypeObject()) {
                for (const auto &n : kind->getDeviceNames(false)) watch.outputs.push_back(n.toStdString());
                for (const auto &n : kind->getDeviceNames(true)) watch.inputs.push_back(n.toStdString());
            }
            const auto missing = [&watch] {
                const bool out = !watch.chosenOutput.empty() && watch.chosenOutput != watch.openOutput;
                return "“" + (out ? watch.chosenOutput : watch.chosenInput) + "”";
            };
            switch (settings::deviceChange(watch)) {
            case settings::DeviceChange::Hold:
                returnedDeviceGuard_.clear();
                if (!holdingDevice_ && root_) {
                    const auto playing = watch.openOutput.empty() ? std::string("no output")
                                                                  : "“" + watch.openOutput + "”";
                    root_->status.setAudioDeviceProblem(juce::String::fromUTF8(
                        (missing() + " is not connected. ADI plays through " + playing + " until it is back.").c_str()));
                }
                holdingDevice_ = true;
                if (settingsWindow_)
                    settingsWindow_->panel().refreshValues();
                return;
            case settings::DeviceChange::Return: {
                if (returnedDeviceGuard_.blocked(watch.chosenOutput, watch.chosenInput))
                    return;
                const auto said = missing();
                holdingDevice_ = false;
                if (const auto error = reopenReturnedAudioDevice(
                        manager_, *settings_, juce::String::fromUTF8(watch.chosenOutput.c_str()),
                        juce::String::fromUTF8(watch.chosenInput.c_str()), inputPermitted, bridge_.get());
                    error.isNotEmpty()) {
                    returnedDeviceGuard_.noteFailure(watch.chosenOutput, watch.chosenInput);
                    holdingDevice_ = true;
                    report("The audio device " + said + " is back but did not open: " + error.toStdString());
                } else {
                    returnedDeviceGuard_.clear();
                    if (root_) {
                        root_->status.setAudioDeviceProblem({});
                        root_->say(said + " is back.");
                    }
                }
                applyInputChannels();
                return; // the reopen's own change message saves its grant
            }
            case settings::DeviceChange::Keep:
                returnedDeviceGuard_.clear();
                holdingDevice_ = false;
                break;
            }
        }
        if (!hasDevice)
            return;
        // A grant the setting does not offer (WASAPI's 480) keeps the request; the page shows the grant.
        // SC-379: Windows Audio's mode is kept, not folded into shared mode.
        const auto type = juce::String(settings::driverSettingFor(manager_.getCurrentAudioDeviceType().toStdString()));
        std::string why;
        // Keep deferred input choices and leave the system's recording input unnamed.
        const auto keptInput = settings_->get("audio.inputDevice").get<std::string>();
        const auto keptOutput = settings_->get("audio.outputDevice").get<std::string>();
        const bool keepOutputChoice = keptOutput == kNoOutputDevice && setup.outputDeviceName.isEmpty();
        const bool keepInputChoice = !inputPermitted || (systemRecordingInput_ && keptInput.empty()) ||
                                     (keptInput == kNoInputDevice && setup.inputDeviceName.isEmpty());
        if (!settings::keepGrant(*settings_,
                                 {type.toStdString(), keepInputChoice ? keptInput : setup.inputDeviceName.toStdString(),
                                  keepOutputChoice ? keptOutput : setup.outputDeviceName.toStdString(),
                                  static_cast<int>(setup.sampleRate), setup.bufferSize},
                                 {}, why))
            report(why);
        if (!settings_->save(why))
            report(why);
        if (settingsWindow_)
            settingsWindow_->panel().refreshValues();
    }
    void refreshRecordingPreview() {
        const auto &recorder = document_->session().recording();
        root_->arrangement.setRecordingPreview(recorder.preview(), recorder.acceptedFrames(),
                                               document_->landingTake());
    }
    void syncControlHost() {
        if (testLaunch()) return;
        const auto enabled = settings_->get("control.enabled");
        const auto port = settings_->get("control.port");
        const auto origins = settings_->get("control.allowedOrigins");
        const auto location = settings_->get("control.tokenLocation");
        const auto tier = settings_->get("agent.tier");
        const auto maxOps = settings_->get("agent.maxOpsPerRequest");
        const auto minute = settings_->get("agent.maxOpsPerMinute");
        const auto stamp = Payload::array({enabled, port, origins, location, tier, maxOps, minute}).dump();
        if (stamp == controlSettings_) return;
        controlSettings_ = stamp;
        control::AppControlOptions options;
        options.port = port.get<std::uint16_t>();
        auto tokens = juce::StringArray::fromTokens(juce::String(origins.get<std::string>()), ",", "");
        tokens.trim();
        tokens.removeEmptyStrings();
        for (const auto& origin : tokens) options.allowedOrigins.push_back(origin.toStdString());
        options.writeDiscoveryFile = location == "file";
        options.tier = control::tierFromString(tier.get<std::string>()).value_or(control::Tier::Propose);
        options.limits.maxOps = maxOps.get<std::size_t>();
        options.maxOpsPerMinute = minute.get<std::size_t>();
        if (!appControl_) {
            appControl_ = std::make_unique<control::AppControl>([](control::Task action) {
                juce::MessageManager::callAsync(std::move(action));
            }, std::move(options));
        } else {
            appControl_->configure(std::move(options));
        }
        appControl_->attach(document_.get());
        const auto notice = appControl_->syncListener(enabled == true);
        if (!notice.empty()) {
            juce::Logger::writeToLog(juce::String(notice));
            if (root_) root_->say(notice);
            else startupProblem(notice);
        }
    }

    void reloadStoredHistory() {
        if (!pendingHistoryReload_)
            return;
        const auto [generation, target] = *pendingHistoryReload_;
        pendingHistoryReload_.reset();
        if (!document_ || !root_ || installGeneration_ != generation || quitAfterExport_ ||
            pluginStateQuit_.pending())
            return;
        if (projectOpen_ || projectSave_ || installingDocument_) {
            root_->say("Wait for the project to finish opening or saving before restoring a version.");
            return;
        }
        if (document_->recording() || document_->landingTake()) {
            root_->say("Wait for the take to finish before restoring a version.");
            return;
        }
        if (document_->playbackHoldsFreeze()) {
            root_->say("Stop playback first.");
            return;
        }
        const juce::ScopedValueSetter<bool> installing(installingDocument_, true);
        const juce::ScopedValueSetter<bool> reloading(reloadingHistory_, true);
        if (!document_->requirePluginState()) {
            root_->say(document_->error());
            return;
        }
        const auto path = document_->store().path();
        const juce::File file(juce::String::fromUTF8(media::pathUtf8(path).c_str()));
        const auto openingHead = root_->undoHistory.openingHead;
        const auto openedUtc = root_->undoHistory.openedUtc;
        const auto openingLabel = root_->undoHistory.rootLabel;
        const bool needsFirstSave = root_->needsFirstSave;
        const auto history = historyWindow_.value_or(nullptr);
        const bool historyWasVisible = history && history->isVisible();
        window_->setEnabled(false);
        if (history)
            history->setEnabled(false);
        stopImport();
        waitColorCabEdit();
        yieldProjectBackup();
        detachAudio();
        const bool showingSnapshots = root_->undoHistory.snapshotsTab.getToggleState();
        ProjectDocument::HistoryReload result;
        {
            const ScopedLoadingMarker marker(projectPlugins_.guard.get(), path);
            result = document_->reopenAtStoredHistory(target, juce::Time::currentTimeMillis() * 1000);
        }
        if (result.document) {
            install(file, false, std::move(result.document), projectPlugins_, true);
            root_->needsFirstSave = needsFirstSave;
            requestProjectBackup();
            root_->undoHistory.openingHead = openingHead;
            root_->undoHistory.openedUtc = openedUtc;
            root_->undoHistory.rootLabel = openingLabel;
            if (historyWasVisible) {
                if (showingSnapshots)
                    root_->undoHistory.snapshotsTab.onClick();
                historyWindow_ = &root_->undoHistory;
                root_->showUndoHistory();
            }
            root_->say(result.error.empty() ? "Restored project version." : result.error);
        } else if (!result.replayBaseChanged) {
            window_->setEnabled(true);
            if (history)
                history->setEnabled(true);
            if (!noAudio_ && !audioEngineOff_)
                attachAudio();
            root_->undoHistory.refresh();
            root_->say(result.error.empty() ? "Restored project version." : result.error);
        } else {
            ++installGeneration_;
            hotSwap_.reset();
            dismissDocumentPrompts(true);
            replaceProjectPrompt_.reset();
            importStop_.request_stop();
            stopRender();
            closeExport();
            samplePreview_.stop();
            if (appControl_) appControl_->attach(nullptr);
            mainMeterSource_.reset();
            floating_.reset();
            historyWindow_.reset();
            releaseWindow(window_, root_);
            stopImport();
            waitColorCabEdit();
            result.closeAfterFailure(std::move(document_));
            untitledIdentity_.reset();
            untitledFolder_.clear();
            requestProjectBackup();
            if (testLaunch()) {
                report(result.error);
                quitAfterFailedOpen();
            } else {
                chooser_.reset();
                presetChooser_.reset();
                // Wait until the history reload has released the install guard.
                juce::MessageManager::callAsync([this, failed = installGeneration_, message = result.error] {
                    if (juce::JUCEApplicationBase::getInstance() == this && installGeneration_ == failed)
                        offerStartupChoices(message);
                });
            }
        }
    }
    void timerCallback() override {
        // Project open and history reload may replace the host. A nested pump must not do so.
        if (ticking_ || installingDocument_ || (floating_ && floating_->changingWindows()))
            return;
        const juce::ScopedValueSetter<bool> ticking(ticking_, true);
        if (auto deferred = std::exchange(deferredOpen_, {}))
            deferred();
        // The plug-in catalogue's running discovery: its progress, and its result once it has finished.
        if (catalogue_)
            catalogue_->poll();
        wakeDiscoveredPlugins();
        if (!quitAfterExport_ && !pluginStateQuit_.pending())
            advanceProjectOpen();
        pollInterruptedRecordings();
        pollProjectRecovery();
        pollProjectBackups();
        reloadStoredHistory();
        if (std::exchange(quitAfterHistoryReload_, false))
            systemRequestedQuit();
        pollColorCabEdit();
        pollBackgroundAudio();
        if (!document_) {
            pollBackgroundRender();
            pollCollectAndExport();
            return;
        }
        requestProjectSaveCancellation();
        document_->tick(static_cast<std::int64_t>(juce::Time::getMillisecondCounter()));
        pollExportStop();
        pollAudioExport();
        if (appControl_) appControl_->tick(document_.get());
        if (root_) {
            root_->browser.setCurrentProjectSnapshot(projectLibrary_.update(document_->store()));
            root_->refreshMidiControls();
            if (root_->status.setPlaybackProblems(document_->session().problems()))
                root_->arrangement.canvas.repaint();
            if (bridge_) {
                if (bridge_->takeOutputConfigNeeded())
                    applyInputChannels();
                if (auto problem = bridge_->takeDeviceProblem(); problem.isNotEmpty())
                    root_->status.setAudioDeviceProblem(std::move(problem));
            }
            // SC-384: a rate or buffer the engine cannot use, said; cleared when a usable one runs again.
            if (auto format = document_->takeFormatProblem())
                root_->status.setAudioDeviceProblem(juce::String::fromUTF8(format->c_str()));
            if (hotSwap_ && (!root_->browser.isShowing() ||
                             root_->arrangement.geometry.selection.track != hotSwap_->expected.track ||
                             !root_->devices.validExpected(hotSwap_->expected)))
                leaveHotSwap();
            root_->transport.setCpuLoad(live_ ? live_->cpuLoad() : std::nullopt, !noAudio_ && !audioEngineOff_);
            if (live_ && !audioEngineOff_ && root_->state().performanceImpact && root_->state().mixerView) {
                if (const auto timing = document_->session().graph().trackProcessingTime())
                    root_->mixerView.setProcessingTime(&*timing);
            } else {
                root_->mixerView.setProcessingTime(nullptr);
            }
            const auto states = document_->recordStates();
            root_->setRecordStates(states);
            refreshRecordingPreview();
            refreshSamplePreview();
            root_->transport.capture.setEnabled(document_->canCaptureMidi());
            // A take landed (MX-09): its outcome in the Status Bar, its clips selected.
            if (auto landed = document_->takeLanded()) {
                if (std::exchange(startupRecoveryPending_, false) &&
                    (landed->warns() || !document_->canRetireUntitled()))
                    clearUnadoptedUntitled();
                if (projectSave_ && !ProjectDocument::savesCopy(projectSave_->kind) && landed->warns())
                    projectSave_->takeWarning = landed->message + " ";
                root_->say(withWarning(std::exchange(startupTakeOpeningNotice_, {}), landed->message));
                if (landed->ok && !landed->clips.empty())
                    root_->selectLandedClips(landed->clips);
            }
            if (auto rendered = document_->takeTrackRenderStatus())
                root_->say(std::move(*rendered));
            root_->refreshHistoryControls();
        }
        pollBackgroundRender();
        updateProjectSave();
        if (midiPorts_ && root_) {
            // SC-59. Only the message thread resolves the stable port id and touches
            // the project. Reject buffered messages belonging to a previous song.
            MidiInputFeed::RemoteMessage move;
            std::vector<MidiPortListing> remoteInputs;
            for (int n = 0; n < 256 && midiFeed_.popRemote(move); ++n) {
                if (!std::isfinite(move.timeMs) || std::remainder(move.timeMs - remoteOpenedMs_, 4294967296.) < 0)
                    continue;
                if (remoteInputs.empty())
                    for (const auto &listed : midiPorts_->ports())
                        if (listed.input)
                            remoteInputs.push_back({listed.id, listed.name});
                for (const auto &port : midiPorts_->ports())
                    if (port.input && port.open && port.switches.remote && engine::midiInputKey(port.id) == move.portKey) {
                        const auto device = midiRemoteDeviceName(port.id, port.name, remoteInputs);
                        root_->remoteMidi(device, move.channel, move.number, move.value, move.note, move.timeMs, port.id);
                        break;
                    }
            }
            // The ports' events go to the session from the device callback (N60); a message arriving
            // lights the MIDI Indicators for 150 ms.
            const auto now = juce::Time::getMillisecondCounter();
            if (const auto activity = midiPorts_->activity(); activity != midiSeen_) {
                midiSeen_ = activity;
                midiLitUntil_ = now + 150;
            }
            root_->setMidiIn(midiSeen_ != 0 && static_cast<juce::int32>(midiLitUntil_ - now) > 0);
            if (const auto activity = midiPorts_->outputActivity(); activity != midiOutSeen_) {
                midiOutSeen_ = activity;
                midiOutLitUntil_ = now + 150;
            }
            root_->setMidiOut(midiOutSeen_ != 0 && static_cast<juce::int32>(midiOutLitUntil_ - now) > 0);
        }
        if (floating_) {
            floating_->collect();
            syncMixView(*floating_, *root_);
        }
        pollCollectAndExport();
        if (quitExportProbe_)
            advanceQuitExportProbe();
        if (exportDropProbe_ != juce::File{}) {
            runExportDropProbe();
            return;
        }
#if JUCE_WINDOWS
        if (nativeExport_) {
            advanceNativeExport();
            return;
        }
#endif
        if (exportDoorsProbe_ != juce::File{}) {
            runExportDoorsProbe();
            return;
        }
        if (exportBatchProbe_ != juce::File{}) {
            runExportBatchProbe();
            return;
        }
        if (smokeOutput_ != juce::File{}) {
            // Native-window smoke: software screenshot only, never an audio device.
            if (!window_->isShowing() || window_->getPeer() == nullptr) {
                setApplicationReturnValue(1);
                stopTimer();
                quit();
                return;
            }
            root_->frame();
            juce::Component *shown = window_.get();
            if (smokeSettings_ && applicationCommand(AppCommands::Settings)) {
                settingsWindow_->panel().showPage("Audio");
                shown = &settingsWindow_->panel();
            }
            juce::Image image(juce::Image::ARGB, shown->getWidth(), shown->getHeight(), true,
                              juce::SoftwareImageType{});
            {
                juce::Graphics graphics(image);
                shown->paintEntireComponent(graphics, true);
            }
            auto stream = smokeOutput_.createOutputStream();
            if (!stream || !juce::PNGImageFormat{}.writeImageToStream(image, *stream))
                setApplicationReturnValue(1);
            stopTimer();
            quit();
        }
    }
    bool noAudio_ = false, smokeSettings_ = false, nativeExport_ = false;
    juce::File smokeOutput_, exportDropProbe_, exportDoorsProbe_, exportBatchProbe_;
    std::shared_ptr<QuitExportProbe> quitExportProbe_;
    bool headlessProbe() const {
        return nativeExport_ || quitExportProbe_ || exportDropProbe_ != juce::File{} || exportDoorsProbe_ != juce::File{} ||
               exportBatchProbe_ != juce::File{};
    }
    bool controlTest_ = false;
    bool testLaunch() const { return smokeOutput_ != juce::File{} || controlTest_; }
    std::unique_ptr<settings::AppSettings> settings_;
    std::unique_ptr<control::AppControl> appControl_;
    std::string controlSettings_;
    std::optional<DiagnosticLog> diagnosticLog_;
    std::string startupNotice_;
    std::uint64_t startupScanJob_ = 0;
    audio::DecodeCacheLimits cacheLimits_;
    std::unique_ptr<AppCommands> commands_;
    device::JuceDeviceLoader loader_;
    // The plug-in catalogue's service (DF-W34, N58), declared after the loader it drives so it goes
    // first, and the Settings' plug-in folders the last discovery searched.
    std::unique_ptr<PluginCatalogueService> catalogue_;
    struct StartupScanNotice {
        std::string opening;
        std::uint64_t job = 0;
    };
    std::optional<StartupScanNotice> startupScanNotice_;
    std::string pluginSourcesKey_;
    bool discoverWakePending_ = false;
    std::vector<std::pair<int, std::string>> audioOutputs_, monoAudioOutputs_;
    // The MIDI port host (SRF-05) and until when the MIDI Indicators stay lit.
    // The ports' one consumer (N60), declared before the port host that publishes to it and the
    // processor and the bridge that pump it, so it outlives all three.
    MidiInputFeed midiFeed_;
    double remoteOpenedMs_ = 0;
    MidiOutputFeed midiOutputFeed_;
    std::unique_ptr<MidiPortHost> midiPorts_;
    std::uint64_t midiSeen_ = 0, midiOutSeen_ = 0;
    juce::uint32 midiLitUntil_ = 0, midiOutLitUntil_ = 0;
    struct PendingProjectOpen {
        juce::File file;
        std::filesystem::path path;
        ProjectPluginLoad plugins;
        std::optional<LoadingMarker> crashed;
        std::unique_ptr<ProjectDocument::OpenJob> job;
    };
    std::optional<PendingProjectOpen> projectOpen_;
    std::function<void()> deferredOpen_;
    std::unique_ptr<ProjectProgressWindow> openProgress_;
    bool installingDocument_ = false, ticking_ = false;
    std::optional<std::pair<std::uint64_t, HistoryRestoreTarget>> pendingHistoryReload_;
    bool reloadingHistory_ = false, quitAfterHistoryReload_ = false, quitAfterProjectSave_ = false;
    struct PendingProjectSave {
        juce::File file;
        SaveKind kind;
        std::string sourceIdentity, takeWarning;
        bool createdFolder = false, cancelling = false, switched = false, makeDefault = false;
    };
    std::optional<PendingProjectSave> projectSave_;
    std::unique_ptr<ProjectProgressWindow> saveProgress_;
    struct BackupRequest {
        std::filesystem::path project;
        AppliedSource source;
        backup::Schedule::Revision revision;
    };
    struct BackupJobResult {
        BackupRequest request;
        StoreFileResult outcome;
        std::vector<ProjectBackup> obsolete;
        bool yielded = false; // stopped for another job; queue it again
    };
    struct RestoreJobResult {
        std::filesystem::path path;
        StoreFileResult outcome;
        std::uint64_t generation;
    };
    using InterruptedTake = engine::recording_recovery::LaunchTake;
    std::future<std::vector<InterruptedTake>> interruptedRecordings_;
    std::optional<InterruptedTake> startupTake_;
    bool startupRecoveryPending_ = false;
    std::string startupTakeOpeningNotice_;
    juce::File startupProject_;
    juce::Component::SafePointer<juce::AlertWindow> recordingRecoveryPrompt_;
    std::future<BackupJobResult> backupJob_;
    std::weak_ptr<render::HeavyJobLease> backupLease_;
    std::future<RestoreJobResult> restoreJob_;
    std::stop_source backupStop_;
    juce::Component::SafePointer<juce::AlertWindow> backupPrompt_;
    // SC-173: the launch's choices while it has no song, and the words they were offered with.
    juce::Component::SafePointer<juce::AlertWindow> startupPrompt_;
    std::string startupChoices_;
    std::vector<BackupRequest> pendingProjectBackups_;
    bool probeBackups_ = false;
    backup::Schedule backupSchedule_;
    AppliedSource backupScheduleSource_;
    std::unique_ptr<ProjectDocument> document_;
    // SC-320: the marker a project's plug-in loads leave while they run, and what the current document's
    // loader holds off.
    ProjectPluginLoad projectPlugins_;
    ScanStatusLine scanLine_; // SC-330: the scan's progress in the Status Bar
    std::unique_ptr<juce::FileChooser> presetChooser_; // SC-329: Load Preset File
    std::optional<juce::AudioDeviceManager::AudioDeviceSetup> userDeviceChoice_;
    ReturnedDeviceGuard returnedDeviceGuard_;
    bool holdingDevice_ = false; // SC-378
    bool systemRecordingInput_ = false, audioPermissionPending_ = false, launchPermissionsAsked_ = false;
    std::future<void> localNetworkProbe_;
    std::function<void(bool)> afterAudioPermission_;
    bool audioEngineOff_ = false;                           // SC-385
    std::optional<media::FileIdentity> untitledIdentity_;
    std::filesystem::path untitledFolder_;
    std::shared_ptr<const MainMeterSource> mainMeterSource_;
    engine::SamplePreview samplePreview_;
    std::string previewError_;
    juce::AudioDeviceManager manager_;
    BackgroundAudio backgroundAudio_;
    // The document with the keyboard in front of it, which the bridge drives (N60).
    std::unique_ptr<LiveMidiProcessor> live_;
    std::unique_ptr<device::DeviceBridge> bridge_;
    std::unique_ptr<AdiWindow> window_;
    AdiRootComponent *root_ = nullptr;
    std::unique_ptr<FloatingHost> floating_;
    std::unique_ptr<CopyHistoryChoice> chooserHistory_;
    std::unique_ptr<juce::FileChooser> chooser_;
    std::optional<juce::ScopedMessageBox> replaceProjectPrompt_;
    // The library index's owner and what it last listed (D1).
    std::thread libraryThread_;
    std::shared_ptr<LibraryOwner> libraryOwner_;
    settings::Value libraryPreferences_;
    std::shared_ptr<const BrowserLibrarySnapshot> library_;
    ProjectLibrary projectLibrary_;
    bool libraryReady_ = false;
    std::vector<LibraryFolder> pendingPlaces_;
    // Collect and Export's worker. Completion becomes visible at thread exit.
    std::thread export_;
    std::future<StoreFileResult> exportResult_;
    std::string exportName_;
    bool quitAfterExport_ = false;
    // The import with choices' worker (E5) and whether it runs.
    std::thread import_;
    std::shared_ptr<std::atomic<bool>> importing_;
    std::stop_source importStop_;
    std::optional<ColorCabEdit> colorCabEdit_;
    // Moves with every install, so a worker's result finds the document it was for, or nothing.
    std::uint64_t installGeneration_ = 0;
    // Live's device clipboard (manual 23.2.1): the app's, so a copy outlives the document it came
    // from; the engine refuses a paste into another project and says so.
    std::vector<adi::DeviceCopy> deviceClipboard_;
    struct SwapTarget {
        DevicePanelData expected;
        std::optional<std::int32_t> slot;
    };
    std::optional<SwapTarget> hotSwap_;
    juce::Component::SafePointer<juce::AlertWindow> snapshotPrompt_;
    juce::Component::SafePointer<juce::AlertWindow> presetPrompt_;
    juce::Component::SafePointer<juce::AlertWindow> heldOffPrompt_;
    std::unique_ptr<SettingsWindow> settingsWindow_;
    // The Export page (EX-11) and its render: the worker, its stop, and the job counter the renderer
    // names files by.
    std::unique_ptr<AudioExportWindow> exportWindow_;
    ExportPage *exportPage_ = nullptr;
    std::filesystem::path exportChosen_, exportChosenFor_; // the file Choose... picked, and for which song
    ExportPresets exportPresets_;
    FadePresets fadePresets_;
    ExportPreferences exportPreferences_;
    std::optional<AudioExport> audioExport_;
    std::weak_ptr<render::HeavyJobLease> backgroundRender_;
    juce::Component::SafePointer<juce::AlertWindow> exportStopPrompt_;
    std::optional<ExportChoices> exportAfterStop_;
    std::chrono::steady_clock::time_point exportStopDeadline_{};
    std::optional<juce::ScopedMessageBox> exportReplacementPrompt_;
    ExportInterruption exportInterruption_;
    juce::ScopedMessageBox exportInterruptionPrompt_;
    std::function<void()> afterAudioExport_;
    PluginStateQuit pluginStateQuit_;
    juce::ScopedMessageBox pluginStateQuitPrompt_, closeWarning_;
    bool closing_ = false, quitPosted_ = false, startedAfterFirstOpen_ = false;
    std::thread render_;
    std::shared_ptr<render::HostDispatch> renderHost_;
    std::future<ExportCompletion> renderDone_;
    std::shared_ptr<std::atomic<bool>> renderAlive_ = std::make_shared<std::atomic<bool>>(true);
    std::optional<juce::Component::SafePointer<UndoHistoryPanel>> historyWindow_;
};
} // namespace adi::ui
START_JUCE_APPLICATION(adi::ui::AdiApplication)
