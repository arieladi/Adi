// SPDX-License-Identifier: AGPL-3.0-or-later

#include "juce/agent_launch_settings.hpp"

#include "adi/media/media_ops.hpp"
#include "adi/media/zip_writer.hpp"
#include "adi/settings/bundle.hpp"
#include "adi/settings/store.hpp"
#include "temp_directory.hpp"

#include <miniz.h>

#include <array>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <utility>

namespace {

using namespace adi;
using namespace adi::control;
using namespace adi::settings;

constexpr std::array launchKeys{kNativeAgentEnabledKey, kAgentNodeExecutableKey, kAgentHelperEntryKey,
                                kAgentModelKey, kAgentProviderLocationKey, kAgentEndpointKey,
                                kAgentCredentialAccountKey};

void require(bool condition, const char* description) {
    if (!condition) throw std::runtime_error(description);
}

void set(AppSettings& settings, const char* key, const Value& value) {
    std::string reason;
    if (!settings.set(key, value, {}, reason)) throw std::runtime_error(reason);
}

Value readZipJson(const std::filesystem::path& file, const char* name) {
    std::ifstream input(file, std::ios::binary);
    const std::string bytes(std::istreambuf_iterator<char>{input}, {});
    mz_zip_archive archive{};
    require(mz_zip_reader_init_mem(&archive, bytes.data(), bytes.size(), 0) != 0, "open settings bundle");
    std::size_t size = 0;
    const std::unique_ptr<void, decltype(&mz_free)> member{
        mz_zip_reader_extract_file_to_heap(&archive, name, &size, 0), &mz_free};
    mz_zip_reader_end(&archive);
    require(member != nullptr, "read settings bundle member");
    return Value::parse(std::string_view(static_cast<const char*>(member.get()), size));
}

void launchResolution(const std::filesystem::path& root) {
    AppSettings settings(appdata::App::Daw, root / "settings.json");
    settings.setLogUserChanges(false);
    std::string reason;
    require(!resolveAgentLaunch(settings, reason) && !reason.empty(), "new installation starts off");
    const auto node = root / "trusted Node executable";
    const std::string helper = media::pathUtf8(root / "trusted agent" / "main.js");
    set(settings, kAgentNodeExecutableKey, media::pathUtf8(node));
    set(settings, kAgentHelperEntryKey, helper);
    set(settings, kAgentModelKey, "model-id");
    set(settings, kAgentEndpointKey, "http://127.0.0.1:11434/v1");
    require(!resolveAgentLaunch(settings, reason), "configured settings cannot imply an opt-in");
    set(settings, kNativeAgentEnabledKey, true);
    auto launch = resolveAgentLaunch(settings, reason);
    require(launch && reason.empty(), "valid launch resolves without probing nonexistent files");
    require(launch->command.executable == node && launch->command.arguments == std::vector<std::string>{helper},
            "absolute paths and spaces are preserved with the script passed as one argument");
    require(launch->provider.kind == AgentProviderKind::Local && launch->provider.model == "model-id" &&
            launch->provider.endpoint == "http://127.0.0.1:11434/v1" && launch->provider.credentialAccount.empty(),
            "local provider configuration stays exact and a keychain account is optional");

    const auto invalidSetting = [&](const char* key, std::string bad) {
        const auto original = settings.get(key);
        set(settings, key, std::move(bad));
        require(!resolveAgentLaunch(settings, reason) && !reason.empty(), "invalid configuration is refused");
        set(settings, key, original);
    };
    invalidSetting(kAgentNodeExecutableKey, "node");
    invalidSetting(kAgentHelperEntryKey, "agent/main.js");
    invalidSetting(kAgentHelperEntryKey, "");
    invalidSetting(kAgentModelKey, "   ");
    invalidSetting(kAgentModelKey, std::string(257, 'x'));
    invalidSetting(kAgentCredentialAccountKey, "line\nbreak");
    for (const auto* endpoint : {"", "127.0.0.1:11434", "ws://127.0.0.1", "http:///v1", "http://127.1",
                                 "http://127.01.0.1", "http://0x7f000001", "http://127.0.0.1:0",
                                 "http://127.0.0.1:65536", "http://127.0.0.1:/v1", "http://[::g]",
                                 "http://name:password@127.0.0.1/v1", "http://127.0.0.1/v1?key=secret",
                                 "http://127.0.0.1/v1#fragment", "http://127.0.0.1\\remote.invalid/v1",
                                 "https://models.example.invalid/v1", "http://localhost./v1"})
        invalidSetting(kAgentEndpointKey, endpoint);
    for (const auto* endpoint : {"http://localhost:11434/v1", "http://[::1]:11434/v1",
                                 "https://[0:0:0:0:0:0:0:1]/v1", "HTTP://127.0.0.2/v1"}) {
        set(settings, kAgentEndpointKey, endpoint);
        const auto local = resolveAgentLaunch(settings, reason);
        require(local && local->provider.kind == AgentProviderKind::Local, "accept explicit canonical loopback");
    }
    set(settings, kAgentProviderLocationKey, "remote");
    require(!resolveAgentLaunch(settings, reason), "remote location requires a non-loopback endpoint");
    for (const auto* endpoint : {"https://models.example.invalid/v1", "https://10.0.0.8:443/v1",
                                 "https://[2001:db8::1]/v1"}) {
        set(settings, kAgentEndpointKey, endpoint);
        set(settings, kAgentCredentialAccountKey, "studio account");
        const auto remote = resolveAgentLaunch(settings, reason);
        require(remote && remote->provider.kind == AgentProviderKind::Lan && remote->provider.endpoint == endpoint &&
                remote->provider.credentialAccount == "studio account" && remote->provider.vendor.empty(),
                "explicit remote endpoint uses the compatible provider with a keychain reference");
    }
    require(settings.save(reason), "save explicit configuration");
    auto corrupted = settings.stored();
    corrupted[kAgentProviderLocationKey] = "unknown";
    corrupted[kAgentEndpointKey] = "http://127.0.0.1/v1";
    const auto badSettings = root / "bad-location.json";
    std::ofstream(badSettings) << Value{{"schema", kSettingsSchema}, {"app", appdata::displayName(settings.app())},
                                        {"values", corrupted}};
    AppSettings reopened(appdata::App::Daw, badSettings);
    require(reopened.status() == LoadStatus::Loaded && !resolveAgentLaunch(reopened, reason),
            "invalid persisted provider location cannot fall through to default local opt-in");
}

void configurationOwnership(const std::filesystem::path& root) {
    AppSettings settings(appdata::App::Daw, root / "ownership.json");
    settings.setLogUserChanges(false);
    set(settings, kNativeAgentEnabledKey, true);
    set(settings, kAgentCredentialAccountKey, "studio account");
    const auto preset = makePreset(settings, "AI Setup", {"AI"});
    for (const auto* key : launchKeys) {
        const auto* row = settings::find(key);
        require(row && row->scope == settings::Scope::App && row->page == "AI" && !row->agentMayChange && !row->portable,
                "each launch setting is owned by the existing app AI Settings page");
        const auto denied = agentSet(settings, AgentTier::Apply, key, row->defaultValue, "test", 0);
        require(!denied.ok && !preset.values.contains(key), "agent calls and presets cannot supply launch settings");
    }
    set(settings, kNativeAgentEnabledKey, false);
    const Value importedValues{{kNativeAgentEnabledKey, true}, {kAgentCredentialAccountKey, "bundle-account"},
                               {"agent.maxOpsPerMinute", 42}};
    const auto exported = root / "settings-export.zip";
    require(exportBundle(settings, {Preset{"crafted", {"AI"}, importedValues}}, exported).ok,
            "ordinary settings still export with launch preferences configured");
    const auto doc = readZipJson(exported, "settings.json");
    const auto presetDoc = readZipJson(exported, "presets/1.json");
    require(!doc.at("values").contains(kNativeAgentEnabledKey) &&
            !doc.at("values").contains(kAgentCredentialAccountKey) &&
            !presetDoc.at("values").contains(kNativeAgentEnabledKey) &&
            presetDoc.at("values").contains("agent.maxOpsPerMinute"),
            "bundle export leaves launch configuration out of settings and supplied presets");

    const auto manifestPath = root / "manifest.json";
    const auto documentPath = root / "import-settings.json";
    std::ofstream(manifestPath) << readZipJson(exported, "manifest.json");
    auto bundleDoc = doc;
    bundleDoc["values"] = importedValues;
    std::ofstream(documentPath) << bundleDoc;
    const auto incoming = root / "bundle.zip";
    {
        media::ZipWriter writer(incoming);
        require(writer.addFile(manifestPath, "manifest.json") && writer.addFile(documentPath, "settings.json") &&
                writer.finish(), "write a raw bundle carrying launch fields");
    }
    const auto imported = importBundle(incoming, settings, {});
    require(imported.ok && imported.applied == 1 && imported.skipped.size() == 2 &&
            settings.get(kNativeAgentEnabledKey) == false &&
            settings.get(kAgentCredentialAccountKey) == "studio account" &&
            settings.get("agent.maxOpsPerMinute") == 42,
            "bundle import skips native launch configuration and applies ordinary settings");
    require(applyPreset(settings, Preset{"crafted", {"AI"}, importedValues}, {}).applied == 1 &&
            settings.get(kNativeAgentEnabledKey) == false &&
            settings.get(kAgentCredentialAccountKey) == "studio account",
            "applying crafted presets skips launch settings");
}

}  // namespace

int main() {
    try {
        const adi::test::TempDirectory temp("agent_launch_settings", "explicit");
        launchResolution(temp.path());
        configurationOwnership(temp.path());
        std::cout << "Native agent settings resolve explicit launch and remain installation-owned\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
