// SPDX-License-Identifier: AGPL-3.0-or-later
#include "app_audio_page.hpp"
#include "adi/settings/device_grant.hpp"
#include "ui_look.hpp"
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#endif
namespace adi::ui {
namespace {
juce::String milliseconds(double seconds) { return juce::String(seconds * 1000, 2) + " ms"; }
#if JUCE_WINDOWS
using Microsoft::WRL::ComPtr;

struct WasapiApartment {
    HRESULT status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~WasapiApartment() { if (SUCCEEDED(status)) CoUninitialize(); }
};

ComPtr<IMMDevice> wasapiRenderEndpoint(IMMDeviceEnumerator &enumerator, const juce::String &outputName) {
    ComPtr<IMMDevice> endpoint;
    if (outputName.isEmpty()) {
        // The pinned JUCE WASAPI driver uses the multimedia endpoint for its default output.
        if (FAILED(enumerator.GetDefaultAudioEndpoint(eRender, eMultimedia, endpoint.GetAddressOf())))
            return {};
        return endpoint;
    }
    // PKEY_Device_FriendlyName, as used by JUCE's WASAPI enumeration.
    constexpr PROPERTYKEY friendlyNameKey{
        {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
    ComPtr<IMMDeviceCollection> endpoints;
    UINT count = 0;
    if (FAILED(enumerator.EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, endpoints.GetAddressOf())) ||
        FAILED(endpoints->GetCount(&count)))
        return {};
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> candidate;
        ComPtr<IPropertyStore> properties;
        if (FAILED(endpoints->Item(i, candidate.GetAddressOf())) ||
            FAILED(candidate->OpenPropertyStore(STGM_READ, properties.GetAddressOf())))
            continue;
        PROPVARIANT value{};
        const bool named = SUCCEEDED(properties->GetValue(friendlyNameKey, &value)) && value.vt == VT_LPWSTR &&
                           juce::String(value.pwszVal) == outputName;
        (void)PropVariantClear(&value);
        if (named) {
            // JUCE appends suffixes to duplicate names. Leave an ambiguous choice to the driver.
            if (endpoint)
                return {};
            endpoint = std::move(candidate);
        }
    }
    return endpoint;
}

double wasapiRenderRate(const juce::String &outputName) {
    const WasapiApartment apartment;
    if (FAILED(apartment.status) && apartment.status != RPC_E_CHANGED_MODE)
        return 0.;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(enumerator.GetAddressOf()))))
        return 0.;
    const auto endpoint = wasapiRenderEndpoint(*enumerator.Get(), outputName);
    ComPtr<IAudioClient> client;
    if (!endpoint || FAILED(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr,
                                             reinterpret_cast<void **>(client.GetAddressOf()))))
        return 0.;
    WAVEFORMATEX *format = nullptr;
    const HRESULT status = client->GetMixFormat(&format);
    const std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> owned(format, &CoTaskMemFree);
    return SUCCEEDED(status) && owned ? static_cast<double>(owned->nSamplesPerSec) : 0.;
}
#endif
} // namespace
juce::BigInteger channelBits(const std::set<int> &active, int count) {
    juce::BigInteger bits;
    for (const int channel : active)
        if (channel >= 1 && channel <= count)
            bits.setBit(channel - 1);
    return bits;
}
settings::ChannelConfig channelConfigFor(const settings::AppSettings &store, const std::string &device, int inputs,
                                         int outputs) {
    if (auto kept = settings::channelConfig(store, device))
        return *kept;
    return settings::defaultChannelConfig(inputs, outputs);
}
std::vector<ExternalAudioInput> externalAudioInputsFor(const settings::ChannelConfig &config,
                                                       const juce::BigInteger &active, int inputCount) {
    if (inputCount <= 0)
        return {};
    // The recorder accepts driver buffer indices 0 through 63. A bit's rank counts all
    // active physical channels, including those only opened by another configured option.
    constexpr int maxRecordingInputs = 64;
    std::vector<int> callbackIndices(static_cast<std::size_t>(inputCount), -1);
    int packed = 0;
    for (int bit = active.findNextSetBit(0); bit >= 0 && bit < inputCount && packed < maxRecordingInputs;
         bit = active.findNextSetBit(bit + 1))
        callbackIndices[static_cast<std::size_t>(bit)] = packed++;
    const auto inputAt = [&](int physical) {
        return physical >= 1 && physical <= inputCount ? callbackIndices[static_cast<std::size_t>(physical - 1)] : -1;
    };

    std::vector<ExternalAudioInput> inputs;
    for (const auto &mono : config.monoInputs) {
        const int channel = inputAt(mono.channel);
        if (mono.on && channel >= 0)
            inputs.push_back({"ext:mono:" + std::to_string(mono.channel), settings::displayName(mono),
                              {static_cast<std::uint32_t>(channel)}});
    }
    for (const auto &pair : config.stereoInputs) {
        if (!pair.on || pair.left >= inputCount)
            continue;
        const int left = inputAt(pair.left), right = inputAt(pair.left + 1);
        if (left >= 0 && right >= 0)
            inputs.push_back({"ext:stereo:" + std::to_string(pair.left), settings::displayName(pair),
                              {static_cast<std::uint32_t>(left), static_cast<std::uint32_t>(right)}});
    }
    return inputs;
}
namespace {
// DF-W51: a combined driver (such as ASIO) can supply active input channels without populating
// setup.inputDeviceName. Resolve its device name unless the user explicitly chose No Device.
juce::String effectiveInputDeviceName(juce::AudioDeviceManager &manager, const settings::AppSettings &store) {
    const auto setup = manager.getAudioDeviceSetup();
    if (setup.inputDeviceName.isNotEmpty())
        return setup.inputDeviceName;
    if (store.get("audio.inputDevice") == kNoInputDevice)
        return {};
    const auto *type = manager.getCurrentDeviceTypeObject();
    auto *const device = manager.getCurrentAudioDevice();
    if (type && !type->hasSeparateInputsAndOutputs() && device &&
        !device->getInputChannelNames().isEmpty() && !device->getActiveInputChannels().isZero())
        return device->getName();
    return {};
}
} // namespace
std::vector<ExternalAudioInput> readExternalAudioInputs(juce::AudioDeviceManager &manager,
                                                        const settings::AppSettings &store) {
    auto *device = manager.getCurrentAudioDevice();
    if (device == nullptr || !device->isOpen())
        return {};
    const auto inputName = effectiveInputDeviceName(manager, store);
    if (inputName.isEmpty() && store.get("audio.inputDevice") == kNoInputDevice)
        return {};
    const int inputs = device->getInputChannelNames().size();
    const auto config = channelConfigFor(store, inputName.toStdString(), inputs,
                                         device->getOutputChannelNames().size());
    return externalAudioInputsFor(config, device->getActiveInputChannels(), inputs);
}
std::vector<std::pair<int, std::string>> readExternalAudioOutputs(juce::AudioDeviceManager &manager,
    const settings::AppSettings &store, const engine::OutputChannelMap &granted,
    std::vector<std::pair<int, std::string>> &monos) {
    monos.clear();
    auto *device = manager.getCurrentAudioDevice();
    if (!device || !device->isOpen())
        return {};
    const auto setup = manager.getAudioDeviceSetup();
    const auto config = channelConfigFor(store, setup.outputDeviceName.toStdString(),
        device->getInputChannelNames().size(), device->getOutputChannelNames().size());
    for (const auto &mono : config.monoOutputs)
        if (mono.on && mono.channel >= 1 && mono.channel <= engine::OutputChannelMap::maximumChannels &&
            granted.packedMono(mono.channel - 1) >= 0)
            monos.emplace_back(mono.channel - 1, mono.name.empty() ? std::to_string(mono.channel) : mono.name);
    std::vector<std::pair<int, std::string>> choices;
    for (const auto &pair : config.stereoOutputs)
        if (pair.left >= 1 && pair.left <= 63 &&
            pair.on && granted.packedPair(pair.left - 1) >= 0) {
            const auto label = std::to_string(pair.left) + "/" + std::to_string(pair.left + 1);
            choices.emplace_back(pair.left - 1, pair.name.empty() ? label : pair.name);
        }
    std::ranges::sort(choices, {}, &std::pair<int, std::string>::first);
    return choices;
}
bool disablesTrackOutput(std::string_view ref, std::span<const std::pair<int, std::string>> pairs,
                         std::span<const std::pair<int, std::string>> singles, const settings::ChannelConfig &edited) {
    const bool mono = ref.starts_with("ext:mono:");
    const auto active = mono ? singles : pairs;
    for (const auto &[first, name] : active) {
        if (ref != (mono ? "ext:mono:" : "ext:stereo:") + std::to_string(first + 1)) continue;
        if (mono)
            return std::ranges::none_of(edited.monoOutputs, [first](const auto &channel) {
                return channel.on && channel.channel == first + 1;
            });
        return std::ranges::none_of(edited.stereoOutputs, [first](const auto &pair) {
            return pair.on && pair.left == first + 1;
        });
    }
    return false;
}
bool keepChannelConfig(settings::AppSettings &store, const std::string &device, bool inputs,
                       const settings::ChannelConfig &edited, std::string &why) {
    auto record = settings::channelConfig(store, device).value_or(edited);
    if (inputs) {
        record.monoInputs = edited.monoInputs;
        record.stereoInputs = edited.stereoInputs;
    } else {
        record.monoOutputs = edited.monoOutputs;
        record.stereoOutputs = edited.stereoOutputs;
    }
    return settings::setChannelConfig(store, device, record, {}, why) && store.save(why);
}
juce::String useChannelConfig(juce::AudioDeviceManager &manager, const settings::AppSettings &store, bool inputPermitted) {
    auto *device = manager.getCurrentAudioDevice();
    if (device == nullptr)
        return {};
    auto setup = manager.getAudioDeviceSetup();
    const auto inputName = inputPermitted ? effectiveInputDeviceName(manager, store) : juce::String{};
    const int ins = device->getInputChannelNames().size(), outs = device->getOutputChannelNames().size();
    const auto in = channelConfigFor(store, inputName.toStdString(), ins, outs);
    const auto out = channelConfigFor(store, setup.outputDeviceName.toStdString(), ins, outs);
    setup.useDefaultInputChannels = setup.useDefaultOutputChannels = false;
    setup.inputDeviceName = inputName;
    setup.inputChannels = inputName.isEmpty() ? juce::BigInteger{} : channelBits(in.activeInputs(), ins);
    setup.outputChannels = setup.outputDeviceName.isEmpty() ? juce::BigInteger{} : channelBits(out.activeOutputs(), outs);
    if (setup == manager.getAudioDeviceSetup())
        return {};
    return manager.setAudioDeviceSetup(setup, true);
}
juce::String BackgroundAudio::update(juce::AudioDeviceManager &manager, const settings::AppSettings &store,
                                     bool foreground, bool playing) {
    if (!foreground) {
        const auto mode = store.get("audio.releaseDeviceInBackground");
        if (mode == "always" || (mode == "whenStopped" && !playing)) {
            if (manager.getCurrentAudioDevice() != nullptr) {
                manager.closeAudioDevice();
                released = true;
            }
            return {};
        }
    }
    // Like restartLastAudioDevice, but return the driver's error once on failure.
    if (std::exchange(released, false) && manager.getCurrentAudioDevice() == nullptr)
        return manager.setAudioDeviceSetup(manager.getAudioDeviceSetup(), false);
    return {};
}
juce::String BackgroundAudio::reopenForPlayback(juce::AudioDeviceManager &manager, const settings::AppSettings &store,
                                                bool foreground) {
    return released ? update(manager, store, foreground, true) : juce::String{};
}
std::string audioStartupDriver(const settings::AppSettings &store) {
#if JUCE_LINUX
    // Existing ALSA configurations predate the Linux backend setting.
    if (store.stored().contains("audio.linuxBackend"))
        return store.get("audio.linuxBackend").get<std::string>();
#endif
    return store.get("audio.driverType").get<std::string>();
}
static juce::AudioIODeviceType *availableDriver(juce::AudioDeviceManager &manager, const std::string &choice) {
    for (auto *type : manager.getAvailableDeviceTypes()) {
        const auto name = type->getTypeName();
        if (!settings::driverSettingNames(choice, name.toStdString()))
            continue;
        if (name == "JACK")
            type->scanForDevices(); // the server may have started since the last scan
        // JUCE lists JACK even without a server. initialise() would silently pick a
        // different type if this one had no devices and save that over the choice.
        if ((name == "JACK" || name == "ALSA") && type->getDeviceNames(false).isEmpty() &&
            type->getDeviceNames(true).isEmpty())
            return nullptr;
        return type;
    }
    return nullptr;
}
bool selectAudioDriver(juce::AudioDeviceManager &manager, const std::string &choice) {
    const auto *type = availableDriver(manager, choice);
    if (!type)
        return false;
    manager.setCurrentAudioDeviceType(type->getTypeName(), true);
    return true;
}
bool selectDefaultAudioDriver(juce::AudioDeviceManager &manager, const std::string &preferred) {
    auto *type = preferred.empty() ? nullptr : availableDriver(manager, preferred);
    if (!type)
        for (auto *candidate : manager.getAvailableDeviceTypes())
            if (!candidate->getDeviceNames(false).isEmpty() || !candidate->getDeviceNames(true).isEmpty()) {
                type = candidate;
                break;
            }
    if (!type)
        return false;
    // setCurrentAudioDeviceType restores the last setup for that type, even
    // with zero channels requested. Select just the type, with no device names.
    juce::XmlElement closed("DEVICESETUP");
    closed.setAttribute("deviceType", type->getTypeName());
    return manager.initialise(0, 0, &closed, false).isEmpty();
}
juce::AudioDeviceManager::AudioDeviceSetup audioStartupSetup(const settings::AppSettings &store) {
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    setup.inputDeviceName = store.get("audio.inputDevice").get<std::string>();
    setup.outputDeviceName = store.get("audio.outputDevice").get<std::string>();
    // A zero rate tells JUCE to use the device's current rate. Keep a rate the user has already saved.
    if (store.stored().contains("audio.sampleRate"))
        setup.sampleRate = store.get("audio.sampleRate").get<double>();
    setup.bufferSize = store.get("audio.bufferSize").get<int>();
    return setup;
}
#if !JUCE_MAC
AudioInputPermission audioInputPermission() {
    constexpr auto recordAudio = juce::RuntimePermissions::recordAudio;
    return juce::RuntimePermissions::isGranted(recordAudio) ? AudioInputPermission::granted
                                                            : AudioInputPermission::notDetermined;
}
void requestAudioInputPermission(std::function<void(bool)> complete) {
    juce::RuntimePermissions::request(juce::RuntimePermissions::recordAudio, std::move(complete));
}
bool openMicrophoneSettings() {
#if JUCE_WINDOWS
    return juce::URL("ms-settings:privacy-microphone").launchInDefaultBrowser();
#else
    return false;
#endif
}
#endif
MicrophoneNotice microphoneNotice(AudioInputPermission permission) {
    using Action = MicrophoneNotice::Action;
    switch (permission) {
    case AudioInputPermission::notDetermined:
        return {Action::ask, "ADI has not been allowed to use the microphone yet, so no audio input can open.",
                "Allow Microphone"};
    case AudioInputPermission::denied:
        return {Action::openSettings,
                "Microphone access is off for ADI, so no audio input can open or record. Turn ADI on in "
                "Privacy & Security > Microphone, then reopen ADI.",
                "Open System Settings"};
    case AudioInputPermission::granted:
        break;
    }
    return {};
}

namespace {
bool playableGrant(juce::AudioIODevice &device) {
    return engine::supportedDeviceRate(device.getCurrentSampleRate()) &&
           engine::supportedDeviceBuffer(device.getCurrentBufferSizeSamples());
}
// A device may accept the request and then grant its own format. Try one supported
// combination, checking the actual device again after both setup and channel changes.
juce::String configureOpenedDevice(juce::AudioDeviceManager &manager, const settings::AppSettings &store,
                                   int requestedBuffer, bool inputPermitted) {
    const auto closeWith = [&](const juce::String &why) {
        manager.closeAudioDevice();
        return why;
    };
    auto *device = manager.getCurrentAudioDevice();
    if (!device || !device->isOpen())
        return closeWith("No audio device is open.");
    if (!playableGrant(*device)) {
        auto compatible = manager.getAudioDeviceSetup();
        compatible.sampleRate = device->getCurrentSampleRate();
        compatible.bufferSize = device->getCurrentBufferSizeSamples();
        if (!engine::supportedDeviceRate(compatible.sampleRate)) {
            const auto rates = device->getAvailableSampleRates();
            const auto available = std::find_if(rates.begin(), rates.end(), engine::supportedDeviceRate);
            if (available != rates.end())
                compatible.sampleRate = *available;
        }
        if (!engine::supportedDeviceBuffer(compatible.bufferSize)) {
            const int preferred = requestedBuffer > 0 ? std::min(requestedBuffer, 4096) : 512;
            int closest = 0;
            for (const int frames : device->getAvailableBufferSizes())
                if (engine::supportedDeviceBuffer(frames) &&
                    (closest == 0 || std::abs(frames - preferred) < std::abs(closest - preferred)))
                    closest = frames;
            compatible.bufferSize = closest;
        }
        if (!engine::supportedDeviceRate(compatible.sampleRate) || !engine::supportedDeviceBuffer(compatible.bufferSize))
            return closeWith("The audio device offers no playable rate and buffer size.");
        if (const auto why = manager.setAudioDeviceSetup(compatible, false); why.isNotEmpty())
            return closeWith(why);
        device = manager.getCurrentAudioDevice();
        if (!device || !device->isOpen() || !playableGrant(*device))
            return closeWith("The audio device could not run at a playable rate and buffer size.");
    }
    if (const auto why = useChannelConfig(manager, store, inputPermitted); why.isNotEmpty())
        return closeWith(why);
    device = manager.getCurrentAudioDevice();
    if (!device || !device->isOpen() || !playableGrant(*device))
        return closeWith("The audio device could not run at a playable rate and buffer size.");
    return {};
}
} // namespace
std::string audioPlaybackProblem(juce::AudioIODevice *device, bool engineOff, bool preview) {
    if (engineOff)
        return "The audio engine is off. Press Ctrl+Alt+Shift+E to turn it on.";
    if (!device || !device->isOpen() || !playableGrant(*device) ||
        (preview && device->getActiveOutputChannels().isZero()))
        return preview ? "Choose an audio output in Settings > Audio to preview samples."
                       : "Choose a working audio device in Settings > Audio to play.";
    return {};
}
juce::String openAudioDevice(juce::AudioDeviceManager &manager, const juce::AudioDeviceManager::AudioDeviceSetup &setup,
                             const settings::AppSettings &store, bool inputPermitted,
                             const std::function<void(const std::string &)> &openingDevice) {
    auto requested = setup;
    if (!inputPermitted || requested.inputDeviceName == kNoInputDevice)
        requested.inputDeviceName.clear();
    const auto openInputOnly = [&]() -> juce::String {
        auto inputOnly = requested;
        inputOnly.outputDeviceName.clear();
        inputOnly.useDefaultOutputChannels = false;
        inputOnly.outputChannels.clear();
        if (const auto why = manager.initialise(2, 0, nullptr, false, {}, &inputOnly); why.isNotEmpty()) {
            manager.closeAudioDevice();
            return why;
        }
        if (const auto why = configureOpenedDevice(manager, store, inputOnly.bufferSize, true); why.isNotEmpty())
            return why;
        const auto *device = manager.getCurrentAudioDevice();
        if (!device || !device->getActiveOutputChannels().isZero() || device->getActiveInputChannels().isZero()) {
            manager.closeAudioDevice();
            return "No usable input-only setup is available.";
        }
        return {};
    };
    if (requested.outputDeviceName == kNoOutputDevice) {
        if (requested.inputDeviceName.isEmpty()) {
            manager.closeAudioDevice();
            return {};
        }
        if (const auto why = openInputOnly(); why.isNotEmpty())
            return "The audio input \"" + requested.inputDeviceName + "\" could not be opened: " + why;
        return {};
    }
    const auto openOutput = [&](const juce::AudioDeviceManager::AudioDeviceSetup &candidate) -> juce::String {
        auto opening = candidate;
        if (openingDevice) {
            (void)manager.getAvailableDeviceTypes();
            if (const auto *driver = manager.getCurrentDeviceTypeObject()) {
                auto output = opening.outputDeviceName;
                if (output.isEmpty())
                    output = driver->getDeviceNames(false)[driver->getDefaultDeviceIndex(false)];
                auto devices = driver->getTypeName() + " / " + (output.isEmpty() ? "system output" : output);
                if (opening.inputDeviceName.isNotEmpty()) devices += " / " + opening.inputDeviceName;
                openingDevice(devices.toStdString());
            }
        }
#if JUCE_WINDOWS
        // JUCE uses 44.1 kHz for automatic requests when the unopened WASAPI device reports zero.
        // Read the endpoint's mix format to request its own rate.
        if (opening.sampleRate == 0.) {
            (void)manager.getAvailableDeviceTypes();
            if (const auto *driver = manager.getCurrentDeviceTypeObject();
                driver && driver->getTypeName().startsWith("Windows Audio"))
                opening.sampleRate = wasapiRenderRate(opening.outputDeviceName);
        }
#endif
        const auto error = manager.initialise(opening.inputDeviceName.isEmpty() ? 0 : 2, 2, nullptr, true, {}, &opening);
        if (error.isNotEmpty())
            return error;
        auto *device = manager.getCurrentAudioDevice();
        if (device == nullptr || !device->isOpen() || device->getActiveOutputChannels().isZero())
            return "No usable audio output is available.";
        return configureOpenedDevice(manager, store, candidate.bufferSize, inputPermitted);
    };
    const auto error = openOutput(requested);
    if (error.isEmpty())
        return {};
    if (requested.inputDeviceName.isNotEmpty()) {
        auto outputOnly = requested;
        outputOnly.inputDeviceName.clear();
        if (openOutput(outputOnly).isEmpty())
            return "The audio input \"" + requested.inputDeviceName + "\" could not be opened: " + error;
    }
    if (requested.outputDeviceName.isEmpty()) {
        auto outputOnly = requested;
        outputOnly.inputDeviceName.clear();
        const auto tryOtherOutputs = [&](juce::AudioIODeviceType &driver) {
            const auto names = driver.getDeviceNames(false);
            const auto preferred = names[driver.getDefaultDeviceIndex(false)];
            auto alternative = outputOnly;
            for (const auto &name : names) {
                if (name == preferred)
                    continue;
                alternative.outputDeviceName = name;
                if (openOutput(alternative).isEmpty())
                    return true;
            }
            return false;
        };
        auto *const initialDriver = manager.getCurrentDeviceTypeObject();
        if (initialDriver && tryOtherOutputs(*initialDriver))
            return {};
        // The user has no driver preference. Try the remaining drivers without letting JUCE
        // auto-open a device during the type switch. Each attempt below opens output only.
        if (audioStartupDriver(store).empty() && requested.inputDeviceName.isEmpty()) {
            const juce::AudioDeviceManager::AudioDeviceSetup empty;
            for (auto *driver : manager.getAvailableDeviceTypes()) {
                if (driver == initialDriver || driver->getDeviceNames(false).isEmpty())
                    continue;
                (void)manager.initialise(0, 0, nullptr, false, {}, &empty);
                manager.setCurrentAudioDeviceType(driver->getTypeName(), false);
                if (openOutput(outputOnly).isEmpty() || tryOtherOutputs(*driver))
                    return {};
            }
        }
    }
    // SC-375: keep an explicitly configured, permitted input if only the output is unavailable.
    const auto output = setup.outputDeviceName.isNotEmpty() ? "\"" + setup.outputDeviceName + "\""
                                                            : juce::String("the system's output");
    juce::String input;
    if (requested.inputDeviceName.isNotEmpty() && openInputOnly().isEmpty())
        input = manager.getAudioDeviceSetup().inputDeviceName;
    return "The audio output " + output + " could not be opened: " + error +
           (input.isNotEmpty() ? " The input \"" + input + "\" is open." : juce::String()) +
           " Choose an output in Settings > Audio.";
}
juce::String openRecordingInput(juce::AudioDeviceManager &manager, const settings::AppSettings &store) {
    const juce::String configured(store.get("audio.inputDevice").get<std::string>());
    if (configured == kNoInputDevice)
        return "Choose an audio input in Settings > Audio before recording.";
    if (auto *device = manager.getCurrentAudioDevice(); device && !device->getActiveInputChannels().isZero() &&
        (configured.isEmpty() || configured == manager.getAudioDeviceSetup().inputDeviceName)) {
        if (!playableGrant(*device))
            return "Choose a supported rate and buffer size in Settings > Audio before recording.";
        return {};
    }
    (void)manager.getAvailableDeviceTypes();
    auto *type = manager.getCurrentDeviceTypeObject();
    if (type == nullptr)
        return "No audio driver is open.";
    const auto names = type->getDeviceNames(true);
    if (names.isEmpty())
        return "This computer has no audio input to record from.";
    const auto index = type->getDefaultDeviceIndex(true);
    const auto chosen = configured.isNotEmpty() ? configured : names[juce::isPositiveAndBelow(index, names.size()) ? index : 0];
    auto setup = manager.getAudioDeviceSetup();
    const auto before = setup;
    setup.inputDeviceName = chosen;
    setup.useDefaultInputChannels = false;
    setup.inputChannels.clear();
    setup.inputChannels.setRange(0, 2, true);
    auto error = manager.setAudioDeviceSetup(setup, true);
    if (error.isEmpty())
        error = useChannelConfig(manager, store);
    if (error.isEmpty()) {
        auto *device = manager.getCurrentAudioDevice();
        if (!device || !device->isOpen())
            error = "No audio input opened.";
        else if (!playableGrant(*device)) {
            const auto rate = device->getCurrentSampleRate();
            const auto hz = rate >= 0. && rate < 1.e9 && std::floor(rate) == rate
                                ? juce::String(static_cast<int>(rate)) : juce::String(rate, 2);
            const auto frames = device->getCurrentBufferSizeSamples();
            (void)manager.setAudioDeviceSetup(before, true);
            return hz + " Hz, " + juce::String(frames) + " samples unsupported. Choose an input in Settings > Audio.";
        }
    }
    if (error.isNotEmpty()) {
        (void)manager.setAudioDeviceSetup(before, true);
        return "The input \"" + chosen + "\" could not be opened: " + error;
    }
    if (const auto *device = manager.getCurrentAudioDevice(); device == nullptr || device->getActiveInputChannels().isZero())
        return "Enable an input channel in Settings > Audio before recording.";
    return {};
}
juce::String reopenReturnedAudioDevice(juce::AudioDeviceManager &manager, const settings::AppSettings &store,
                                       const juce::String &chosenOutput, const juce::String &chosenInput,
                                       bool inputPermitted) {
    const bool hadDevice = manager.getCurrentAudioDevice() != nullptr;
    const auto before = manager.getAudioDeviceSetup();
    auto back = before;
    const auto saved = audioStartupSetup(store);
    if (chosenOutput.isNotEmpty())
        back.outputDeviceName = chosenOutput;
    else if (store.get("audio.outputDevice") == kNoOutputDevice)
        back.outputDeviceName.clear();
    if (!inputPermitted || store.get("audio.inputDevice") == kNoInputDevice)
        back.inputDeviceName.clear();
    else if (chosenInput.isNotEmpty())
        back.inputDeviceName = chosenInput;
    // Always restore saved.sampleRate (0 when unset, so the returning device takes its native clock
    // rather than inheriting the fallback device's rate).
    back.sampleRate = saved.sampleRate;
    if (saved.bufferSize > 0)
        back.bufferSize = saved.bufferSize;
    // JUCE's default channel counts can still be zero from an input-only or output-only fallback.
    back.useDefaultOutputChannels = back.useDefaultInputChannels = false;
    back.outputChannels.clear();
    back.inputChannels.clear();
    if (back.outputDeviceName.isNotEmpty())
        back.outputChannels.setRange(0, 2, true);
    if (back.inputDeviceName.isNotEmpty())
        back.inputChannels.setRange(0, 2, true);
    const auto fail = [&](const juce::String &why) {
        if (hadDevice)
            (void)manager.setAudioDeviceSetup(before, false);
        return why;
    };
    if (const auto error = manager.setAudioDeviceSetup(back, true); error.isNotEmpty())
        return fail(error);
    if (const auto error = configureOpenedDevice(manager, store, back.bufferSize, inputPermitted); error.isNotEmpty())
        return fail(error);
    return {};
}
AudioDevicePage::ChannelButtons::ChannelButtons() {
    setTitle("Channel Configuration");
    addAndMakeVisible(input);
    addAndMakeVisible(output);
}
void AudioDevicePage::ChannelButtons::resized() {
    const int half = (getWidth() - 6) / 2;
    input.setBounds(0, 0, half, getHeight());
    output.setBounds(getWidth() - half, 0, half, getHeight());
}
AudioDevicePage::MicrophoneAccess::MicrophoneAccess() {
    setTitle("Microphone Access");
    text.setMinimumHorizontalScale(1.f);
    text.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(text);
    addAndMakeVisible(button);
}
void AudioDevicePage::MicrophoneAccess::resized() {
    const int width = std::min(getWidth() / 2, 150);
    button.setBounds(getWidth() - width, 0, width, getHeight());
    text.setBounds(0, 0, std::max(0, getWidth() - width - 6), getHeight());
}
void AudioDevicePage::setMicrophoneHooks(MicrophoneHooks hooks) {
    microphoneHooks_ = std::move(hooks);
    refresh();
}
void AudioDevicePage::microphoneClicked() {
    switch (notice_.action) {
    case MicrophoneNotice::Action::ask:
        microphoneHooks_.ask([page = juce::Component::SafePointer<AudioDevicePage>(this)](bool granted) {
            if (page == nullptr)
                return;
            if (!granted) {
                page->error_ = "Microphone access was not allowed.";
                page->refresh();
                return;
            }
            // Now the input chosen (or the system's) can open: as choosing it again would.
            const auto kept = page->settings_.get("audio.inputDevice").get<std::string>();
            page->apply([&kept](auto &setup) {
                setup.inputDeviceName = kept == kNoInputDevice ? juce::String() : juce::String::fromUTF8(kept.c_str());
            });
        });
        break;
    case MicrophoneNotice::Action::openSettings:
        if (!microphoneHooks_.openSettings())
            error_ = "System Settings could not be opened. Open Privacy & Security > Microphone yourself.";
        refresh();
        break;
    case MicrophoneNotice::Action::none:
        break;
    }
}
AudioDevicePage::AudioDevicePage(juce::AudioDeviceManager &manager, settings::AppSettings &store)
    : manager_(manager), settings_(store) {
    setTitle("Audio Device");
    for (auto &h : headings_)
        addAndMakeVisible(h);
    driver_.setTitle("Driver Type");
    input_.setTitle("Audio Input Device");
    output_.setTitle("Audio Output Device");
    sampleRate_.setTitle("In/Out Sample Rate");
    bufferSize_.setTitle("Buffer Size");
    for (auto *c : {&driver_, &input_, &output_, &sampleRate_, &bufferSize_})
        addAndMakeVisible(c);
    addAndMakeVisible(channels);
    addChildComponent(microphone);
    microphone.button.onClick = [this] { microphoneClicked(); };
    channels.input.onClick = [this] { openConfig(true); };
    addAndMakeVisible(hardware);
    hardware.onClick = [this] {
        auto *device = manager_.getCurrentAudioDevice();
        if (device == nullptr || !device->hasControlPanel())
            return;
        // As JUCE's own device selector: the panel is the driver's; when it says something changed, the
        // device is closed and opened again, and the page shows what it grants now.
        const auto before = manager_.getAudioDeviceSetup();
        if (!device->showControlPanel())
            return;
        manager_.closeAudioDevice();
        manager_.restartLastAudioDevice();
        error_ = manager_.getCurrentAudioDevice() == nullptr ? juce::String("The device did not reopen after its Hardware Setup.")
                                                            : juce::String();
        finishSetupChange(manager_.getAudioDeviceSetup() != before);
    };
    channels.output.onClick = [this] { openConfig(false); };
    driver_.onChange = [this] {
        const auto before = manager_.getAudioDeviceSetup();
        const auto previousDriver = manager_.getCurrentAudioDeviceType();
        if (!selectAudioDriver(manager_, driver_.getText().toStdString())) {
            error_ = driver_.getText() + " is not available.";
            refresh();
            return;
        }
        error_ = manager_.getCurrentAudioDevice() == nullptr ? driver_.getText() + " could not open a device."
                                                             : useChannelConfig(manager_, settings_,
                                                                   microphoneHooks_.permission() == AudioInputPermission::granted);
        finishSetupChange(previousDriver != manager_.getCurrentAudioDeviceType() ||
                          before != manager_.getAudioDeviceSetup());
    };
    input_.onChange = [this] {
        // SC-383: No Device is kept as itself, apart from the empty name of the system's input.
        std::string why;
        const bool none = input_.getSelectedId() == 1;
        const auto permission = microphoneHooks_.permission();
        if (!none && permission != AudioInputPermission::granted) {
            // Save the choice without opening the device or invoking an OS prompt from Settings.
            if (!settings_.set("audio.inputDevice", input_.getText().toStdString(), {settings::Actor::User, {}, 0}, why) ||
                !settings_.save(why)) {
                error_ = juce::String::fromUTF8(why.c_str());
            } else {
                error_ = permission == AudioInputPermission::notDetermined
                             ? "The input is saved. Use Allow Microphone to open it."
                             : "The input is saved. It opens once microphone access is on for ADI.";
            }
            refresh();
            return;
        }
        const auto previousInput = settings_.get("audio.inputDevice");
        const bool hadStoredInput = settings_.stored().contains("audio.inputDevice");
        if (none)
            (void)settings_.set("audio.inputDevice", std::string(kNoInputDevice), {settings::Actor::User, {}, 0}, why);
        apply([none, this](auto &setup) { setup.inputDeviceName = none ? juce::String() : input_.getText(); });
        if (none && error_.isNotEmpty()) {
            // A refused output-only setup must keep the previous input preference.
            if (hadStoredInput)
                (void)settings_.set("audio.inputDevice", previousInput, {settings::Actor::User, {}, 0}, why);
            else
                (void)settings_.reset("audio.inputDevice", {settings::Actor::User, {}, 0}, why);
            refresh();
            return;
        }
        // Recording can start before the app's asynchronous device-change notification.
        const auto bound = manager_.getAudioDeviceSetup().inputDeviceName;
        if (!none && error_.isEmpty() && bound.isNotEmpty() && settings_.get("audio.inputDevice") == kNoInputDevice)
            (void)settings_.set("audio.inputDevice", bound.toStdString(), {settings::Actor::User, {}, 0}, why);
        if (none && error_.isEmpty() && manager_.getCurrentAudioDevice() == nullptr && !settings_.save(why))
            error_ = juce::String::fromUTF8(why.c_str());
    };
    output_.onChange = [this] {
        const bool none = output_.getSelectedId() == 1;
        apply([none, this](auto &setup) {
            setup.outputDeviceName = none ? juce::String() : output_.getText();
        });
        // A refused input-only setup must keep the previous output preference.
        if (error_.isNotEmpty())
            return;
        if (none || settings_.get("audio.outputDevice") == kNoOutputDevice) {
            const auto bound = manager_.getAudioDeviceSetup().outputDeviceName;
            const auto value = none ? std::string(kNoOutputDevice) : bound.toStdString();
            std::string why;
            if (!settings_.set("audio.outputDevice", value, {settings::Actor::User, {}, 0}, why) || !settings_.save(why))
                error_ = juce::String::fromUTF8(why.c_str());
            refresh();
        }
    };
    sampleRate_.onChange = [this] {
        apply([this](auto &setup) { setup.sampleRate = sampleRate_.getText().getDoubleValue(); });
    };
    bufferSize_.onChange = [this] {
        apply([this](auto &setup) { setup.bufferSize = bufferSize_.getText().getIntValue(); });
    };
    manager_.addChangeListener(this);
    setSize(500, contentHeight());
    refresh();
}
AudioDevicePage::~AudioDevicePage() {
    closeConfig();
    manager_.removeChangeListener(this);
}
void AudioDevicePage::clearHeld() {
    for (auto &rows : held_)
        rows.clear();
    setSize(getWidth(), contentHeight());
    resized();
}
bool AudioDevicePage::hold(const std::string &key, SettingRow &row) {
    // Live shows the channel configuration as its two buttons and their dialogs, not as a field.
    if (key == "audio.channelConfig")
        return true;
    const auto at = std::find(kSections.begin(), kSections.end(), row.setting.section);
    if (at == kSections.end())
        return false;
    auto &rows = held_[static_cast<std::size_t>(at - kSections.begin())];
    rows.emplace_back(&row);
    addAndMakeVisible(row);
    setSize(getWidth(), contentHeight());
    resized();
    return true;
}
std::vector<AudioDevicePage::Line> AudioDevicePage::lines(std::array<int, 3> &headingY, int &height) {
    std::vector<Line> out;
    int y = 0;
    auto chooser = [&out, &y](const char *name, juce::Component &control, int width) {
        out.push_back({name, &control, width, nullptr, nullptr, y});
        y += SettingRow::kHeight;
    };
    auto read = [&out, &y](const char *name, const juce::String &value) {
        out.push_back({name, nullptr, 0, &value, nullptr, y});
        y += SettingRow::kHeight;
    };
    auto held = [this, &out, &y](std::size_t section) {
        for (const auto &row : held_[section])
            if (row != nullptr) {
                out.push_back({juce::String::fromUTF8(row->setting.label.c_str()), nullptr, 0, nullptr,
                               row.getComponent(), y});
                y += SettingRow::kHeight;
            }
    };
    for (std::size_t s = 0; s < kSections.size(); ++s) {
        headingY[s] = y;
        y += SettingsHeading::kHeight;
        switch (s) {
        case 0:
            chooser("Driver Type", driver_, SettingRow::kWide);
            chooser("Audio Input Device", input_, SettingRow::kWide);
            if (notice_.action != MicrophoneNotice::Action::none)
                chooser("Microphone Access", microphone, SettingRow::kWide);
            chooser("Audio Output Device", output_, SettingRow::kWide);
            chooser("Channel Configuration", channels, SettingRow::kWide);
            chooser("Hardware Setup", hardware, SettingRow::kNarrow);
            held(s);
            break;
        case 1:
            chooser("In/Out Sample Rate", sampleRate_, SettingRow::kNarrow);
            held(s);
            break;
        default:
            chooser("Buffer Size", bufferSize_, SettingRow::kNarrow);
            read("Input Latency", inputLatency_);
            read("Output Latency", outputLatency_);
            held(s);
            read("Overall Latency", overallLatency_);
            break;
        }
    }
    // Room for a device's error under the last line.
    height = y + 20;
    return out;
}
int AudioDevicePage::contentHeight() {
    std::array<int, 3> headingY{};
    int height = 0;
    lines(headingY, height);
    return height;
}
int AudioDevicePage::lineY(const juce::String &name) {
    std::array<int, 3> headingY{};
    int height = 0;
    const auto all = lines(headingY, height);
    for (std::size_t s = 0; s < kSections.size(); ++s)
        if (name == kSections[s])
            return headingY[s];
    for (const auto &line : all)
        if (line.name == name)
            return line.y;
    return -1;
}
ChannelConfigPanel *AudioDevicePage::configPanel() const {
    return dialog_ != nullptr ? dynamic_cast<ChannelConfigPanel *>(dialog_->getContentComponent()) : nullptr;
}
juce::String AudioDevicePage::inputConfigName() const {
    // DF-W51: a combined driver can supply input channels without a separate input name.
    const auto name = manager_.getAudioDeviceSetup().inputDeviceName;
    if (name.isNotEmpty())
        return name;
    const auto *type = manager_.getCurrentDeviceTypeObject();
    auto *const device = manager_.getCurrentAudioDevice();
    if (type && !type->hasSeparateInputsAndOutputs() && device && !device->getInputChannelNames().isEmpty())
        return device->getName();
    return {};
}
void AudioDevicePage::openConfig(bool inputs) {
    auto *device = manager_.getCurrentAudioDevice();
    if (device == nullptr)
        return;
    closeConfig();
    const auto setup = manager_.getAudioDeviceSetup();
    const auto name = inputs ? inputConfigName() : setup.outputDeviceName;
    auto panel = std::make_unique<ChannelConfigPanel>(
        inputs,
        channelConfigFor(settings_, name.toStdString(), device->getInputChannelNames().size(),
                         device->getOutputChannelNames().size()),
        name);
    juce::Component::SafePointer<AudioDevicePage> self(this);
    panel->onOk = [self, inputs, name](const settings::ChannelConfig &edited) {
        // Closing the dialog destroys this callable, so use a local handle afterwards.
        const auto page = self;
        if (page == nullptr)
            return;
        std::string why;
        // Kept with the device, then the device opened with the channels now in use.
        const bool saved = keepChannelConfig(page->settings_, name.toStdString(), inputs, edited, why);
        if (saved && !inputs && page->onOutputConfig)
            page->onOutputConfig(edited);
        if (const auto *active = page->manager_.getCurrentAudioDevice();
            saved && inputs && active && !active->getActiveInputChannels().isZero() &&
            name.isNotEmpty() && page->manager_.getAudioDeviceSetup().inputDeviceName.isEmpty() &&
            page->inputConfigName() == name && page->settings_.get("audio.inputDevice") != kNoInputDevice) {
            const auto target = name;
            page->closeConfig();
            page->apply([&target](auto &current) { current.inputDeviceName = target; });
            return;
        }
        const auto before = page->manager_.getAudioDeviceSetup();
        page->error_ = saved ? useChannelConfig(page->manager_, page->settings_,
                                                 page->microphoneHooks_.permission() == AudioInputPermission::granted)
                             : juce::String::fromUTF8(why.c_str());
        page->closeConfig();
        if (saved)
            page->finishSetupChange(before != page->manager_.getAudioDeviceSetup());
        else
            page->refresh();
    };
    panel->onCancel = [self] {
        if (self != nullptr)
            self->closeConfig();
    };
    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle = inputs ? "Input Config" : "Output Config";
    options.dialogBackgroundColour = look::panel;
    options.content.setOwned(panel.release());
    options.componentToCentreAround = this;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    dialog_ = options.create();
    dialog_->setVisible(true);
}
void AudioDevicePage::closeConfig() {
    if (auto *dialog = dialog_.getComponent()) {
        dialog_ = nullptr;
        delete dialog;
    }
}
void AudioDevicePage::apply(const std::function<void(juce::AudioDeviceManager::AudioDeviceSetup &)> &change) {
    const auto before = manager_.getAudioDeviceSetup();
    auto setup = before;
    const bool inputPermitted = microphoneHooks_.permission() == AudioInputPermission::granted;
    change(setup);
    if (!inputPermitted)
        setup.inputDeviceName.clear();
    else if (before.inputDeviceName.isEmpty() && setup.inputDeviceName.isEmpty() &&
             setup.outputDeviceName == before.outputDeviceName)
        setup.inputDeviceName = effectiveInputDeviceName(manager_, settings_);
    error_ = manager_.setAudioDeviceSetup(setup, true);
    // Another device opens with the channels its own record keeps in use (N20).
    if (error_.isEmpty())
        error_ = useChannelConfig(manager_, settings_, inputPermitted);
    finishSetupChange(before != manager_.getAudioDeviceSetup());
}
void AudioDevicePage::finishSetupChange(bool deviceChanged) {
    if (onSetupChanged)
        onSetupChanged(error_.isEmpty(), error_.isEmpty() && deviceChanged);
    refresh();
}
void AudioDevicePage::changeListenerCallback(juce::ChangeBroadcaster *) { refresh(); }
void AudioDevicePage::refresh() {
    // Never a silent dead end: while the input cannot open, the page says why and offers the way on.
    const auto permission = microphoneHooks_.permission();
    notice_ = microphoneNotice(permission);
    microphone.text.setText(notice_.text, juce::dontSendNotification);
    microphone.text.setTooltip(notice_.text);
    microphone.button.setButtonText(notice_.button);
    microphone.setVisible(notice_.action != MicrophoneNotice::Action::none);
    if (const int height = contentHeight(); getHeight() != 0 && height != getHeight())
        setSize(getWidth(), height);
    else
        resized();
    driver_.clear(juce::dontSendNotification);
    int id = 1;
    for (auto *type : manager_.getAvailableDeviceTypes()) {
        const auto name = type->getTypeName();
        driver_.addItem(name == "JACK" ? juce::String("PipeWire/JACK") : name, id);
        if (name == manager_.getCurrentAudioDeviceType())
            driver_.setSelectedId(id, juce::dontSendNotification);
        ++id;
    }
    auto setup = manager_.getAudioDeviceSetup();
    // A combined driver's active channels must not hide an explicit No Device choice.
    const juce::String keptInput(settings_.get("audio.inputDevice").get<std::string>());
    if (const auto *device = manager_.getCurrentAudioDevice();
        device && keptInput != kNoInputDevice && setup.inputDeviceName.isEmpty() && !device->getActiveInputChannels().isZero())
        setup.inputDeviceName = inputConfigName();
    const bool deferredInput = permission != AudioInputPermission::granted;
    auto devices = [&setup, &keptInput, deferredInput](juce::ComboBox &box, juce::AudioIODeviceType *type,
                                                       bool inputs) {
        box.clear(juce::dontSendNotification);
        box.addItem("No Device", 1);
        if (type == nullptr)
            return;
        int item = 2;
        for (const auto &name : type->getDeviceNames(inputs))
            box.addItem(name, item++);
        const auto &chosen = inputs
                                 ? (setup.inputDeviceName.isEmpty() && deferredInput ? keptInput : setup.inputDeviceName)
                                 : setup.outputDeviceName;
        if (chosen.isEmpty() || (inputs && chosen == kNoInputDevice))
            box.setSelectedId(1, juce::dontSendNotification);
        else
            box.setText(chosen, juce::dontSendNotification);
    };
    auto *type = manager_.getCurrentDeviceTypeObject();
    devices(input_, type, true);
    devices(output_, type, false);
    sampleRate_.clear(juce::dontSendNotification);
    bufferSize_.clear(juce::dontSendNotification);
    inputLatency_ = outputLatency_ = overallLatency_ = {};
    auto *open = manager_.getCurrentAudioDevice();
    channels.input.setEnabled(open != nullptr && !open->getInputChannelNames().isEmpty());
    channels.output.setEnabled(open != nullptr && !open->getOutputChannelNames().isEmpty());
    hardware.setEnabled(open != nullptr && open->hasControlPanel());
    hardware.setTooltip(open == nullptr ? juce::String("No device is open.")
                        : open->hasControlPanel() ? "Opens " + open->getName() + "'s own control panel."
                                                  : juce::String("This driver has no control panel of its own (ASIO drivers do)."));
    if (auto *device = open) {
        int item = 1;
        for (const auto rate : device->getAvailableSampleRates())
            sampleRate_.addItem(juce::String(juce::roundToInt(rate)), item++);
        sampleRate_.setText(juce::String(juce::roundToInt(device->getCurrentSampleRate())),
                            juce::dontSendNotification);
        item = 1;
        for (const auto size : device->getAvailableBufferSizes())
            bufferSize_.addItem(juce::String(size) + " Samples", item++);
        bufferSize_.setText(juce::String(device->getCurrentBufferSizeSamples()) + " Samples",
                            juce::dontSendNotification);
        const double rate = std::max(1., device->getCurrentSampleRate());
        const double in = device->getInputLatencyInSamples() / rate;
        const double out = device->getOutputLatencyInSamples() / rate;
        inputLatency_ = milliseconds(in);
        outputLatency_ = milliseconds(out);
        overallLatency_ = milliseconds(in + out);
    }
    repaint();
}
void AudioDevicePage::resized() {
    const int w = getWidth();
    std::array<int, 3> headingY{};
    int height = 0;
    const auto all = lines(headingY, height);
    for (std::size_t s = 0; s < headings_.size(); ++s)
        headings_[s].setBounds(0, headingY[s], w, SettingsHeading::kHeight);
    for (const auto &line : all) {
        if (line.held != nullptr)
            line.held->setBounds(0, line.y, w, SettingRow::kHeight);
        else if (line.control != nullptr)
            line.control->setBounds(SettingRow::kControlX, line.y + 3,
                                    std::min(line.width, std::max(40, w - SettingRow::kControlX - 8)),
                                    SettingRow::kHeight - 6);
    }
}
void AudioDevicePage::paint(juce::Graphics &g) {
    // Live's names on the left; the latencies are read, not set. A held row draws its own.
    g.setColour(look::text);
    g.setFont(look::font(look::fontHeading));
    std::array<int, 3> headingY{};
    int height = 0;
    for (const auto &line : lines(headingY, height)) {
        if (line.held != nullptr)
            continue;
        g.drawText(line.name, SettingRow::kLabelX, line.y, SettingRow::kControlX - SettingRow::kLabelX - 8,
                   SettingRow::kHeight, juce::Justification::centredLeft);
        if (line.value != nullptr)
            g.drawText(*line.value, SettingRow::kControlX, line.y, SettingRow::kWide, SettingRow::kHeight,
                       juce::Justification::centredLeft);
    }
    // A device that cannot be opened always says so, never switches silently (d11).
    if (error_.isNotEmpty()) {
        g.setColour(look::error);
        g.drawText(error_, SettingRow::kLabelX, height - 20, getWidth() - 24, 16, juce::Justification::centredLeft,
                   true);
    }
}
} // namespace adi::ui
