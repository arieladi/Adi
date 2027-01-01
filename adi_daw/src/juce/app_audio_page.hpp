// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/engine/process.hpp"
#include "adi/settings/channel_config.hpp"
#include "adi/ui/recording_edits.hpp"
#include "ui_channel_config.hpp"
#include "ui_settings.hpp"
#include <juce_audio_devices/juce_audio_devices.h>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>
namespace adi::device {
class DeviceBridge;
} // namespace adi::device
namespace adi::ui {
// The channels one side of a record keeps in use (1-based), as a device's channel bits (0-based),
// for a device with `count` channels on that side.
juce::BigInteger channelBits(const std::set<int> &active, int count);
// What the Input Config and Output Config dialogs start from: the record kept for the device, or
// Live's default for its channel counts (N20; Live 12 manual 17.2).
settings::ChannelConfig channelConfigFor(const settings::AppSettings &, const std::string &device, int inputs,
                                         int outputs);
// Independent enabled mono inputs and stereo pairs, with physical IDs and packed callback indices.
std::vector<ExternalAudioInput> externalAudioInputsFor(const settings::ChannelConfig &, const juce::BigInteger &active,
                                                       int inputCount);
std::vector<ExternalAudioInput> readExternalAudioInputs(juce::AudioDeviceManager &, const settings::AppSettings &);
// Enabled physical pairs and single channels, with any names assigned in Output Config.
std::vector<std::pair<int, std::string>> readExternalAudioOutputs(juce::AudioDeviceManager &,
                                                                 const settings::AppSettings &, const engine::OutputChannelMap &,
                                                                 std::vector<std::pair<int, std::string>> &monos);
bool disablesTrackOutput(std::string_view ref, std::span<const std::pair<int, std::string>> pairs,
                         std::span<const std::pair<int, std::string>> singles, const settings::ChannelConfig &edited);
// Keeps one side of a device's record as a dialog edited it, the other side as it was; saved at
// once. False, and why, when refused.
bool keepChannelConfig(settings::AppSettings &, const std::string &device, bool inputs,
                       const settings::ChannelConfig &edited, std::string &why);
// Opens the current device with the channels its records keep in use: the input device's record
// for the inputs, the output device's for the outputs, Live's default where none is kept. The
// device manager's error, empty when it opened or nothing changed.
juce::String useChannelConfig(juce::AudioDeviceManager &, const settings::AppSettings &, bool inputPermitted = true);
// SC-08: remember only a device that we closed on focus loss. A device turned
// off by the user or lost to a driver error must not be opened by a focus change.
struct BackgroundAudio {
    bool released = false;
    juce::String update(juce::AudioDeviceManager &, const settings::AppSettings &, bool foreground, bool playing);
    juce::String reopenForPlayback(juce::AudioDeviceManager &, const settings::AppSettings &, bool foreground);
};
// SC-393: an empty request permits another driver if the system default fails.
std::string audioStartupDriver(const settings::AppSettings &);
bool selectAudioDriver(juce::AudioDeviceManager &, const std::string &choice);
// Select the preferred backend if available, falling back to the system
// driver. Leave both devices closed until the engine explicitly opens them.
bool selectDefaultAudioDriver(juce::AudioDeviceManager &, const std::string &preferred = {});
// The settings' requested startup devices and buffer. An unset rate follows the output's own rate.
juce::AudioDeviceManager::AudioDeviceSetup audioStartupSetup(const settings::AppSettings &);
enum class AudioInputPermission { granted, notDetermined, denied };
// Checking permission never prompts. The application asks once at launch while undecided (see
// askAtLaunch), from the Audio page's Allow Microphone button, and when recording external audio.
AudioInputPermission audioInputPermission();
void requestAudioInputPermission(std::function<void(bool)> complete);
// Opens the system's microphone privacy settings (macOS: Privacy & Security > Microphone). False where
// the system has no such page to open.
bool openMicrophoneSettings();
// An interactive launch asks while the system has not decided: an input that is never opened
// greys the input's configuration, and no armed track can then reach the prompt at Record.
inline bool askMicrophoneAtLaunch(AudioInputPermission permission, bool interactive) {
    return interactive && permission == AudioInputPermission::notDetermined;
}
// What the Audio page says about microphone access and what its button does. Granted says nothing.
struct MicrophoneNotice {
    enum class Action { none, ask, openSettings };
    Action action = Action::none;
    juce::String text, button;
};
MicrophoneNotice microphoneNotice(AudioInputPermission);
// Opens the named devices and the channels their records keep in use. At startup an input is opened
// only when named and permitted. An empty output name lets JUCE choose the system output.
juce::String openAudioDevice(juce::AudioDeviceManager &, const juce::AudioDeviceManager::AudioDeviceSetup &,
                             const settings::AppSettings &, bool inputPermitted,
                             const std::function<void(const std::string &)> &openingDevice = {});
// Opens the configured or default input for recording, beside the running output. Call after permission.
juce::String openRecordingInput(juce::AudioDeviceManager &, const settings::AppSettings &,
                                device::DeviceBridge *bridge = nullptr);
// SC-378: suppress repeated Return attempts after a returning device fails to open or
// negotiate a playable format, until the device disappears or the user edits Audio settings.
struct ReturnedDeviceGuard {
    std::optional<std::pair<std::string, std::string>> failed;
    [[nodiscard]] bool blocked(const std::string &output, const std::string &input) const {
        return failed && failed->first == output && failed->second == input;
    }
    void noteFailure(std::string output, std::string input) {
        failed.emplace(std::move(output), std::move(input));
    }
    void clear() noexcept { failed.reset(); }
};
// SC-378: reopens a returning device with its saved rate, buffer and Channel Configuration,
// keeping the active side when only the other side returned. Restores the prior device on failure.
juce::String reopenReturnedAudioDevice(juce::AudioDeviceManager &, const settings::AppSettings &,
                                       const juce::String &chosenOutput, const juce::String &chosenInput,
                                       bool inputPermitted = true, device::DeviceBridge *bridge = nullptr);
// SC-383: `audio.inputDevice` / `audio.outputDevice` when the user chose No Device: closed on that
// side, never the system default (which is the empty name a first run keeps).
inline constexpr const char *kNoInputDevice = "No Device";
inline constexpr const char *kNoOutputDevice = "No Device";
// Input-only devices can clock the transport. Sample audition also needs an active output.
std::string audioPlaybackProblem(juce::AudioIODevice *, bool engineOff, bool preview);
// The head of the Settings window's Audio page, as Live 11's (measured 2026-10-27): Audio
// Device (driver type, input and output devices, Channel Configuration), Sample Rate, and
// Latency (buffer size, the input, output and overall latencies). It drives the application's
// device manager, whose own listener writes the choice into the App settings (`audio.*`).
// The registry's other settings in those three sections (N14) stand in them too, after Live's
// own lines: the Settings panel's rows, held here. Driver Error Compensation stands among the
// latencies, between Output and Overall Latency, as Live 11's. `audio.channelConfig` is Live's
// Input Config and Output Config buttons, each opening its dialog (N20).
class AudioDevicePage final : public juce::Component, public SettingsPageHead, private juce::ChangeListener {
  public:
    AudioDevicePage(juce::AudioDeviceManager &, settings::AppSettings &);
    ~AudioDevicePage() override;
    void paint(juce::Graphics &) override;
    void resized() override;
    bool hold(const std::string &key, SettingRow &row) override;
    void refreshFromSettings() override { refresh(); }
    static constexpr std::array<const char *, 3> kSections{"Audio Device", "Sample Rate", "Latency"};
    // A line's top within the page, by its name (Live's for the page's own lines, the setting's
    // label for a held row), or a heading's; -1 when the page has none.
    int lineY(const juce::String &name);
    // Live's two buttons on the Channel Configuration line; each is on while its side of the
    // device has channels.
    struct ChannelButtons final : juce::Component {
        ChannelButtons();
        void resized() override;
        juce::TextButton input{"Input Config"}, output{"Output Config"};
    } channels;
    // SC-380: Live's Hardware Setup: the driver's own control panel (an ASIO driver's, where many set their
    // buffer size). Enabled while the open device has one; the device reopens after it, as the panel may
    // have changed what the driver grants.
    juce::TextButton hardware{"Hardware Setup"};
    // The open dialog, if any.
    ChannelConfigPanel *configPanel() const;
    // The name in the Input Config instructions, independent of the saved setup key.
    juce::String inputConfigName() const;
    // A setup attempt or a saved Input/Output Config edit, including names alone.
    // `applied` is true when the action succeeded; `deviceChanged` is true only when the
    // device manager actually changed its active setup and will notify its listeners.
    std::function<void(bool applied, bool deviceChanged)> onSetupChanged;
    std::function<void(const settings::ChannelConfig &)> onOutputConfig;
    // The system's microphone permission as the page reads and asks for it; the system's own by default.
    struct MicrophoneHooks {
        std::function<AudioInputPermission()> permission = [] { return audioInputPermission(); };
        std::function<void(std::function<void(bool)>)> ask = [](std::function<void(bool)> done) {
            requestAudioInputPermission(std::move(done));
        };
        std::function<bool()> openSettings = [] { return openMicrophoneSettings(); };
    };
    void setMicrophoneHooks(MicrophoneHooks);
    // The Microphone Access line, under the input device while access is not granted: what is wrong
    // in plain words, and Allow Microphone or Open System Settings.
    struct MicrophoneAccess final : juce::Component {
        MicrophoneAccess();
        void resized() override;
        juce::Label text;
        juce::TextButton button;
    } microphone;
    const MicrophoneNotice &microphoneState() const { return notice_; }
    const juce::String &error() const { return error_; }

  private:
    void changeListenerCallback(juce::ChangeBroadcaster *) override;
    // Shows the manager's state: its drivers, devices, rates, buffer sizes and latencies.
    void refresh();
    void finishSetupChange(bool deviceChanged);
    void apply(const std::function<void(juce::AudioDeviceManager::AudioDeviceSetup &)> &);
    // Opens the Input Config or Output Config dialog for the device in use on that side.
    void openConfig(bool inputs);
    void closeConfig();
    // One line under a heading: a chooser, a value read, or a held row.
    struct Line {
        juce::String name;
        juce::Component *control;
        int width;
        const juce::String *value;
        SettingRow *held;
        int y;
    };
    // The lines top to bottom, each at its place; the headings' tops, and the page's height.
    std::vector<Line> lines(std::array<int, 3> &headingY, int &height);
    int contentHeight();
    juce::AudioDeviceManager &manager_;
    settings::AppSettings &settings_;
    std::array<SettingsHeading, 3> headings_{SettingsHeading{kSections[0]}, SettingsHeading{kSections[1]},
                                             SettingsHeading{kSections[2]}};
    juce::ComboBox driver_, input_, output_, sampleRate_, bufferSize_;
    juce::String inputLatency_, outputLatency_, overallLatency_, error_;
    MicrophoneHooks microphoneHooks_;
    MicrophoneNotice notice_;
    void microphoneClicked();
    // The rows held, by section, in the order the panel hands them over.
    std::array<std::vector<juce::Component::SafePointer<SettingRow>>, 3> held_;
    juce::Component::SafePointer<juce::DialogWindow> dialog_;
};
} // namespace adi::ui
