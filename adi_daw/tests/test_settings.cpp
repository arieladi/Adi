// SPDX-License-Identifier: GPL-3.0-or-later
//
// The settings store: ADR-0125 R-01 to R-07 and d1-d3, ADR-0127 d5, ADR-0145,
// ADR-0149, ADR-0152, the director's v1.0 rulings on the registry
// (ADR-0203), and the M0 records' rows (docs/PLAN.md R-e; ADR-0214, ADR-0232).
//
// Every check here runs on every platform, whatever the environment: the
// check count is compared with the README's, so nothing is platform-only.

#include "temp_directory.hpp"

#include "adi/audio/decode.hpp"
#include "adi/media/analysis_cache.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/media/zip_writer.hpp"
#include "adi/settings/bundle.hpp"
#include "adi/settings/catalogue.hpp"
#include "adi/settings/channel_config.hpp"
#include "adi/settings/device_grant.hpp"
#include "adi/settings/registry.hpp"
#include "adi/settings/store.hpp"
#include "adi/ui/export_preferences.hpp"

#include <miniz.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#ifndef ADI_DOCS_DIR
#error "ADI_DOCS_DIR must name adi_daw/docs"
#endif

namespace {

namespace fs = std::filesystem;
namespace appdata = adi::appdata;
using namespace adi::settings;

int g_failures = 0;
int g_checks = 0;

void check(bool cond, const std::string& what) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::printf("  FAIL  %s\n", what.c_str());
    }
}
void section(const char* s) { std::printf("[%s]\n", s); }

constexpr std::int64_t kT0 = 1790253296000000;
const ChangeContext kUser{Actor::User, "", kT0};

std::string readText(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void writeText(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << s;
}

// --- the registry ---------------------------------------------------------------------------

void testRegistry() {
    section("the registry: typed, unique, defaults legal, every project setting has its op");
    std::set<std::string> keys;
    bool unique = true, defaultsLegal = true, pageKnown = true;
    for (const auto& s : registry()) {
        unique = unique && keys.insert(s.key).second;
        std::string why;
        defaultsLegal = defaultsLegal && validate(s, s.defaultValue, why);
        const bool internal = s.page.empty() && s.scope == Scope::App && !s.agentMayChange && s.section.empty();
        pageKnown = pageKnown && (!s.page.empty() || internal) && !s.label.empty() && !s.help.empty();
    }
    check(registry().size() >= 30, "at least thirty settings, saw " + std::to_string(registry().size()));
    check(unique, "every key is unique");
    check(defaultsLegal, "every default is a legal value of its own setting");
    check(pageKnown, "visible settings have a page and all settings carry a label and help");
    const std::vector<std::string> liveTabs = {"Display & Input", "Theme & Colors", "Audio",
                                               "Link",            "Tempo & MIDI",   "File & Folder",
                                               "Library",         "Plug-Ins",       "Record, Warp & Launch",
                                               "Licenses & Updates"};
    const auto pageList = pages();
    check(pageList.size() > liveTabs.size() &&
              std::equal(liveTabs.begin(), liveTabs.end(), pageList.begin()) && pageList.back() == "Project",
          "pages are Live's ten tabs in Live's order, then ADI's own, Project last (ADR-0203 d11; N14)");
    // N14: a setting Live has is on the tab where Live has it: its catalogue row's Part II tab.
    std::string offTab;
    std::size_t onLiveTabs = 0;
    for (const auto& a : answeredRows()) {
        const auto dot = a.row.find(". ");
        const auto slash = a.row.find(" / ");
        if (dot == std::string::npos || slash == std::string::npos) continue;
        const auto tab = a.row.substr(dot + 2, slash - dot - 2);
        if (std::find(liveTabs.begin(), liveTabs.end(), tab) == liveTabs.end()) continue;
        for (const auto& key : a.keys) {
            const auto* s = find(key);
            if (!s || s->scope == Scope::Project) continue;  // project.sampleRate stays on Project
            ++onLiveTabs;
            if (s->page != tab) offTab += "\n        " + key + " on " + s->page + ", Live: " + tab;
        }
    }
    check(onLiveTabs > 120 && offTab.empty(),
          "every setting Live has sits on Live's tab (" + std::to_string(onLiveTabs) + " checked):" + offTab);
    std::string strayedSection;
    for (const auto& s : registry())
        if (!s.section.empty() && std::find(liveTabs.begin(), liveTabs.end(), s.page) == liveTabs.end() &&
            s.page != "Project")
            strayedSection += "\n        " + s.key;
    check(strayedSection.empty(), "sections are Live's, on Live's tabs only:" + strayedSection);
    const auto* linkToggle = find("sync.showLinkToggle");
    check(linkToggle && linkToggle->page == "Link" && linkToggle->section == "Link" &&
              linkToggle->label == "Show Link Toggle" && linkToggle->defaultValue == true,
          "Show Link Toggle: on the Link tab under Link, on, as Live shows Link's switch (ADR-0203 d11)");
    const auto* bufferSize = find("audio.bufferSize");
    const auto* keepLatency = find("audio.keepMonitoringLatency");
    check(bufferSize && bufferSize->section == "Latency" && bufferSize->label == "Buffer Size" && keepLatency &&
              keepLatency->page == "Record, Warp & Launch" && keepLatency->section == "Record",
          "Buffer Size under Audio's Latency; Keep Monitoring Latency in Recorded Audio on Record, Warp & Launch");

    // Project settings are rows changed by ops (R-03): each names one the
    // catalogue actually lists.
    const std::string ops = readText(fs::path(ADI_DOCS_DIR) / "OPS.md");
    bool opsNamed = true;
    int projectCount = 0;
    for (const auto& s : registry()) {
        if (s.scope != Scope::Project) continue;
        ++projectCount;
        opsNamed = opsNamed && !s.op.empty() && ops.find("| `" + s.op + "` |") != std::string::npos;
    }
    check(projectCount >= 3 && opsNamed,
          "every Project setting names an op catalogued in OPS.md 9");

    // ADR-0145's settings.
    const auto* zoom = find("lookfeel.zoomOnSelection");
    check(zoom && zoom->type == Type::Bool && zoom->defaultValue == true && zoom->scope == Scope::App &&
              zoom->page == "Display & Input",
          "Zoom on Selection: an [App] switch under Display & Input, on as Live (ADR-0145 d2 amended by ADR-0203)");
    const auto* resample = find("audio.silentResampling");
    check(resample && resample->type == Type::Bool && resample->page == "Audio" &&
              resample->defaultValue == false,
          "silent resampling: an [App] switch under Audio, off (ADR-0145 d3)");
    const auto* buffer = find("audio.bufferSize");
    const std::vector<Value> sizes = {64, 128, 256, 512, 1024, 2048, 4096};
    check(buffer && buffer->choices == sizes,
          "buffer sizes are exactly 64 to 4096 (ADR-0145 d5)");
    std::string why;
    check(buffer && !validate(*buffer, 32, why), "and 32 is refused: " + why);
    const auto* driver = find("audio.driverType");
    bool noRawAsio = driver != nullptr;
    if (driver)
        for (const auto& c : driver->choices)
            noRawAsio = noRawAsio && (c == "ASIO" || c.get<std::string>().find("ASIO") == std::string::npos);
    check(noRawAsio && driver->help.find("JUCE") != std::string::npos,
          "ASIO is one choice, opened through JUCE; no raw bypass is offered (ADR-0145 d5)");
    const auto* backend = find("audio.linuxBackend");
    check(backend && backend->choices == std::vector<Value>{"ALSA", "PipeWire/JACK"} &&
              find("audio.jackTransportSync") && find("plugins.lv2Folders") &&
              find("plugins.clapFolders"),
          "Linux: the backend, JACK transport sync, CLAP and LV2 folders (ADR-0145 d4)");

    // R-02: the Find box searches names and help text.
    const auto hits = search("zoom selection");
    check(hits.size() == 1 && hits[0]->key == "lookfeel.zoomOnSelection", "Find: 'zoom selection'");
    const auto resampleHits = search("RESAMPLE");
    check(std::any_of(resampleHits.begin(), resampleHits.end(),
                      [](const Setting* s) { return s->key == "audio.silentResampling"; }),
          "Find is case-insensitive and reads help text");
    check(search("no such words anywhere").empty() && search("").empty(),
          "nothing matches nonsense, or an empty query");
}

// --- the director's v1.0 rulings (ADR-0203) ---------------------------------------------------

/// A setting's default, or null when the key is not in the registry.
Value dflt(const char* key) {
    const auto* s = find(key);
    return s ? s->defaultValue : Value();
}

void testRulings() {
    section("the v1.0 rulings: defaults, removals, additions (ADR-0203)");
    check(dflt("audio.bufferSize") == 512 && dflt("audio.sampleRate") == 44100,
          "the device opens at 512 samples and 44.1 kHz by default");
    check(dflt("cache.maxSizeMb") == 20480, "the decoding cache is 20 GB by default");
    const auto* perRequest = find("agent.maxOpsPerRequest");
    check(dflt("agent.maxOpsPerMinute") == 6000 && perRequest && perRequest->defaultValue == 6000 &&
              perRequest->max == 100000,
          "the agent's rate cap and per-request cap are 6000, the latter up to 100000");
    check(dflt("record.warpDetectTempoChanges") == true && dflt("record.discardIncompleteTakes") == false,
          "Warp detects tempo changes, as Auto-Warp; every loop-recording pass is kept, as Live");
    const auto* results = find("library.maxResults");
    check(results && results->defaultValue == 0 && results->min == 0,
          "browser results are unlimited by default: 0 is legal and the default");
    check(dflt("files.copyImportedMedia") == "always" && dflt("lookfeel.wheelChangesParameters") == "never",
          "PD-17 copies imported media by default and the wheel never moves a control");
    {
        adi::test::TempDirectory choices("settings", "import_policy");
        const auto path = choices.path() / "settings.json";
        for (const auto* policy : {"never", "ask", "always"}) {
            AppSettings preferences(appdata::App::Daw, path);
            std::string error;
            check(preferences.set("files.copyImportedMedia", std::string(policy), kUser, error) &&
                      preferences.save(error) &&
                      AppSettings(appdata::App::Daw, path).get("files.copyImportedMedia") == policy,
                  std::string("PD-17 keeps an explicit import policy on reopening: ") + policy);
        }
    }
    const auto* metronome = find("audio.metronomeOutput");
    check(metronome && metronome->defaultValue == "" && metronome->help.find("Cue Out") != std::string::npos,
          "the metronome's empty output is Live's Cue Out");
    const auto* colour = find("lookfeel.autoTrackColor");
    check(colour && colour->type == Type::Bool && colour->defaultValue == true && colour->choices.empty(),
          "auto track colours is Live's switch, on, no longer Cubase's five modes");
    const auto* services = find("agent.asyncServices");
    check(services && services->choices == std::vector<Value>{"builtin", "local", "remote"} &&
              services->defaultValue == "builtin",
          "stem separation is built in by default; local and remote stay (ADR-0064 d4 amended)");

    // Removed: no switch for the out-of-process scan, no Pd externals path, no
    // default send level, no run-effects-when-stopped, and no New track page.
    bool gone = true;
    for (const char* key : {"plugins.scanOutOfProcess", "devices.pdExternalsFolders", "mixing.defaultSendLevelDb",
                            "transport.runFxWhenStoppedMs", "newtrack.faderGainDb", "newtrack.showInMixer",
                            "newtrack.meterMode", "newtrack.sendLevelDb", "newtrack.showEnvelopes",
                            "library.recordFolder"})
        gone = gone && !find(key);
    const auto pageList = pages();
    check(gone && std::find(pageList.begin(), pageList.end(), "New track") == pageList.end(),
          "the removed keys are gone, and the New track page with them");
    const auto* recordFolder = find("files.recordFolder");
    check(recordFolder && recordFolder->type == Type::Path && recordFolder->page == "File & Folder" &&
              recordFolder->defaultValue == "",
          "the default record folder is files.recordFolder on File & Folder, empty for the project's own");

    // Added.
    const auto onPage = [](const char* key, const char* page, const Value& v) {
        const auto* s = find(key);
        return s && s->type == Type::Bool && s->page == page && s->defaultValue == v && s->scope == Scope::App;
    };
    check(onPage("midi.chaseNotes", "Tempo & MIDI", true) && onPage("midi.envelopeAutoReset", "Tempo & MIDI", true),
          "Chase MIDI Notes and MIDI Envelope Auto-Reset: Tempo & MIDI switches, on as Live's Options");
    check(onPage("sync.audioGridderDiscovery", "Plug-Ins", false),
          "plug-in server discovery is local app settings and disabled by default");
    check(onPage("audio.reducedLatencyWhenMonitoring", "Audio", false) &&
              onPage("audio.recordPdcThresholdEnabled", "Audio", false),
          "reduced latency when monitoring, and the PDC bypass when recording: Audio switches, off");
    std::size_t enabledAt = 0, thresholdAt = 0;
    for (std::size_t i = 0; i < registry().size(); ++i) {
        if (registry()[i].key == "audio.recordPdcThresholdEnabled") enabledAt = i;
        if (registry()[i].key == "audio.recordPdcThresholdMs") thresholdAt = i;
    }
    check(enabledAt + 1 == thresholdAt && dflt("audio.recordPdcThresholdMs") == 10.0,
          "the switch sits right before the 10 ms threshold");
    check(onPage("settings.logChanges", "Licenses & Updates", true) && find("settings.logChanges")->section == "Privacy",
          "settings.logChanges: a Privacy switch on Licenses & Updates, on (A6-20)");
    // ADR-0207 d2: the Processing Precision switch, Live's scheme by default.
    const auto* precision = find("audio.processingPrecision");
    check(precision && precision->page == "Audio" && precision->type == Type::Choice &&
              precision->choices == std::vector<Value>{32, 64} && precision->defaultValue == 32 &&
              precision->scope == Scope::App && !precision->agentMayChange,
          "audio.processingPrecision: 32 or 64 on the Audio page, 32 by default, not the agent's");

    // The Export page: the dialog's defaults, and nothing else.
    const auto* fileType = find("export.fileType");
    const auto* depth = find("export.bitDepth");
    const auto* dither = find("export.dither");
    const auto* normalize = find("export.normalize");
    check(fileType && fileType->page == "Export" && fileType->defaultValue == "wav" &&
              fileType->choices == std::vector<Value>{"wav", "aiff", "flac", "mp3", "aac"},
          "export: WAV, AIFF, FLAC, MP3 or AAC, WAV by default");
    check(depth && depth->choices == std::vector<Value>{16, 24, 32} && depth->defaultValue == 24 &&
              dither && dither->defaultValue == "triangular" && dither->choices.size() == 6,
          "SC-535: 24-bit export starts with Triangular, with all six dither choices available");
    check(normalize && normalize->choices == std::vector<Value>{"off", "peak", "loudness"} &&
              normalize->defaultValue == "off" && dflt("export.loudnessTargetLufs") == -14.0 &&
              dflt("export.truePeakCeilingDb") == -1.0 && dflt("export.nameTemplate") == "{project} - {track}",
          "export: normalize off, peak or loudness; -14 LUFS and -1 dBTP; the name template");
    std::size_t exportCount = 0;
    bool exportApp = true, noFolder = true;
    for (const auto& s : registry()) {
        if (s.page != "Export") continue;
        ++exportCount;
        exportApp = exportApp && s.scope == Scope::App;
        noFolder = noFolder && s.type != Type::Path;
    }
    check(exportCount == 7 && exportApp && noFolder && find("files.renderFolder"),
          "the Export page holds seven App settings and no folder: the destination stays files.renderFolder");

    // The defaults the rulings confirmed.
    check(dflt("midi.takeoverMode") == "pickup" && dflt("devices.freezeTailSeconds") == 4.0 &&
              dflt("sync.lanJitterBufferMs") == 40 && dflt("privacy.crashReports") == false &&
              dflt("record.quantize") == "1/16" && dflt("record.importAutoWarp") == false &&
              dflt("lookfeel.showTooltips") == true && dflt("music.middleC") == "C3" &&
              dflt("music.pitchNaming") == "english" && dflt("files.openOnStart") == "template" &&
              dflt("library.backgroundIndexing") == true && dflt("audio.releaseDeviceInBackground") == "never" &&
              dflt("audio.autoMute") == false && dflt("midi.resetOnStop") == true &&
              dflt("midi.insertResetAfterRecord") == true && dflt("transport.stopAtProjectEnd") == false &&
              dflt("editing.bounceReplaces") == "ask" && dflt("editing.importOptions") == "ask",
          "the defaults the rulings confirmed are as ruled");

    // SC-562 (ADR-0286 d1, d5): Live's nine Record Quantization choices, in Live's order; still 1/16.
    const auto* recordQuantize = find("record.quantize");
    check(recordQuantize &&
              recordQuantize->choices == std::vector<Value>{"off", "1/4", "1/8", "1/8T", "1/8+1/8T", "1/16",
                                                            "1/16T", "1/16+1/16T", "1/32"} &&
              recordQuantize->defaultValue == "1/16",
          "record.quantize offers Live's nine choices in Live's order, default 1/16");
    adi::test::TempDirectory temp("settings", "record_quantize");
    AppSettings s(appdata::App::Daw, temp.path() / "settings.json");
    Preset triplets;
    triplets.name = "Triplets";
    triplets.pages = {"Record, Warp & Launch"};
    triplets.values["record.quantize"] = "1/8T";
    const auto applied = applyPreset(s, triplets, kUser);
    check(applied.applied == 1 && applied.skipped.empty() && s.get("record.quantize") == "1/8T",
          "a preset carrying record.quantize 1/8T applies");
}

// --- the M0 records: R-e's registry rows (docs/PLAN.md M0 and 6.2) -------------------------

void testMidiClockSyncDelay() {
    adi::test::TempDirectory temp("settings", "clock-delay");
    const auto file = temp.path() / "settings.json";
    std::string why;
    const auto* delay = find("midi.port.clockSyncDelayMs");
    check(delay && validate(*delay, -300, why) && validate(*delay, 300, why) &&
              !validate(*delay, -300.01, why) && !validate(*delay, 300.01, why),
          "SC-670: the MIDI Clock Sync Delay range includes both endpoints");
    const Value entered = {{"in:1", {{"clockSyncDelayMs", -1000}, {"track", true}}},
                           {"out:1", {{"clockSyncDelayMs", 1000}}}, {"out:2", {{"clockSyncDelayMs", 2.75}}}};
    auto expected = entered;
    expected["in:1"]["clockSyncDelayMs"] = -300;
    expected["out:1"]["clockSyncDelayMs"] = 300;
    writeText(file, Value({{"values", {{"midi.ports", entered}}}}).dump());
    AppSettings ports(appdata::App::Daw, file);
    check(ports.get("midi.ports") == expected, "SC-670: old offsets clamp without losing other ports or switches");
    check(ports.set("midi.ports", entered, kUser, why) && ports.get("midi.ports") == expected &&
              ports.save(why) && Value::parse(readText(file))["values"]["midi.ports"] == expected,
          "SC-670: entering -1000 or 1000 stores -300 or 300 ms and preserves fractional delays");
}

void testM0Records() {
    section("the M0 records: R-e's registry rows (PLAN 6.2; ADR-0203 d4, d9; ADR-0214; ADR-0232)");
    std::string why;
    // ADR-0214 d3: Live's four choices, Auto by default; nothing runs on drop (d1).
    const auto* tap = find("record.startPlaybackWithTapTempo");
    check(tap && tap->type == Type::Bool && tap->page == "Record, Warp & Launch" && tap->section == "Launch",
          "SC-586: Start Playback with Tap Tempo is a launch preference");
    const auto* shortSamples = find("record.shortSampleMode");
    check(shortSamples && shortSamples->page == "Record, Warp & Launch" && shortSamples->section == "Warp/Fades" &&
              shortSamples->choices == std::vector<Value>{"unwarpedOneShot", "warpedOneShot", "warpedLoop", "auto"} &&
              shortSamples->defaultValue == "auto" && !shortSamples->agentMayChange,
          "Loop/Warp Short Samples offers Live's four choices, Auto by default (ADR-0214 d3)");
    check(shortSamples && !validate(*shortSamples, "on", why), "the old on/off values are gone: " + why);
    // ADR-0203 d4, the plan's MX-04: Live's Delay Compensation switch, on.
    const auto* pdc = find("audio.delayCompensation");
    check(pdc && pdc->type == Type::Bool && pdc->page == "Audio" && pdc->defaultValue == true &&
              pdc->scope == Scope::App && !pdc->agentMayChange,
          "audio.delayCompensation: an Audio switch, on, never the agent's (ADR-0203 d4)");
    // ADR-0203 d9: Bitwig's sync-in chooser and its slider are gone.
    check(!find("sync.clockSource") && !find("sync.tempoResponsiveness"),
          "no sync-in chooser and no responsiveness slider: Link and MIDI sync run together (ADR-0203 d9)");
    const auto* autoArm = find("record.autoArmOnSelect");
    check(autoArm && autoArm->type == Type::Choice && autoArm->scope == Scope::App &&
              autoArm->page == "Record, Warp & Launch" && autoArm->section == "Record" &&
              autoArm->defaultValue == "none" && autoArm->choices == std::vector<Value>{"none", "instrumentAndMidi", "all"},
          "new settings keep manual arming and retain both auto-arm options");
    // The plan's SRF-05: midi.port.* has a home, one App record per port.
    const auto* ports = find("midi.ports");
    const auto* portName = find("midi.port.name");
    const auto* newInputTrack = find(kNewMidiInputTrackKey);
    check(newInputTrack && newInputTrack->type == Type::Bool && newInputTrack->scope == Scope::App &&
              newInputTrack->page == "Tempo & MIDI" && newInputTrack->section == "MIDI Ports" &&
              newInputTrack->defaultValue == false,
          "the provisional Track default for new MIDI inputs is an app switch on the MIDI Ports section");
    check(portName && portName->type == Type::Text && portName->scope == Scope::Device &&
              portName->page == "Tempo & MIDI" && portName->section == "MIDI Ports" &&
              portName->defaultValue == "" && !portName->agentMayChange,
          "the last known MIDI port name is a Device text value with an empty default");
    check(ports && ports->type == Type::Record && ports->scope == Scope::App && ports->page == "Tempo & MIDI" &&
              ports->section == "MIDI Ports" && ports->defaultValue == Value::object() && !ports->agentMayChange,
          "midi.ports: an App record on Tempo & MIDI's MIDI Ports section, empty by default (SRF-05)");
    check(ports && validate(*ports, Value({{"in-1", {{"track", true}, {"syncType", "mtc"}, {"clockSyncDelayMs", -2.5}}}}), why),
          "a port's record of midi.port.* fields is legal: " + why);
    check(ports && !validate(*ports, Value({{"in-1", {{"syncType", "smpte"}}}}), why),
          "each field is validated by its own row: " + why);
    check(ports && !validate(*ports, Value({{"in-1", {{"nonsense", 1}}}}), why),
          "a field that is no midi.port.* row is refused: " + why);
    check(ports && !validate(*ports, Value({{"in-1", true}}), why), "a port must be a record: " + why);
    check(ports && !validate(*ports, Value({{"in:shared", {{"name", 10}}}}), why),
          "a saved port name must be text");
    {
        adi::test::TempDirectory temp("settings", "m0");
        const auto file = temp.path() / "settings.json";
        AppSettings s(appdata::App::Daw, file);
        const Value records = {{"in-1", {{"remote", true}}},
                               {"in:shared", {{"name", "Keyboard"}, {"track", true}}},
                               {"out:shared", {{"name", "MIDI Out"}, {"sync", true}}}};
        check(s.get("record.autoArmOnSelect") == "none", "a new settings file starts with manual arm");
        check(s.set("midi.ports", records, kUser, why), "the aggregate stores legacy and directional records: " + why);
        check(!s.set("midi.port.remote", true, kUser, why),
              "and still refuses a per-port row on its own: " + why);
        check(!s.set("midi.port.name", "Wrong scope", kUser, why), "a port name belongs to the aggregate record");
        check(!s.set("record.autoArmOnSelect", "unknown", kUser, why), "invalid auto-arm choices are refused");
        check(s.set("record.autoArmOnSelect", "instrumentAndMidi", kUser, why) &&
                  s.set(kNewMidiInputTrackKey, true, kUser, why) && s.save(why),
              "save named ports with explicit auto-arm and new MIDI input settings: " + why);
        const AppSettings reopened(appdata::App::Daw, file);
        check(reopened.get("midi.ports") == records, "input and output retain distinct names across reload");
        check(reopened.get("record.autoArmOnSelect") == "instrumentAndMidi", "reload preserves the user's explicit choice");
        check(reopened.get(kNewMidiInputTrackKey) == true, "reload preserves the new MIDI input Track preference");
    }
    // The plan's WIN-02 and WIN-04: the window's two records.
    const auto* places = find("window.places");
    check(places && places->type == Type::Record && places->scope == Scope::App && places->page == "Windows" &&
              places->defaultValue == Value::object() && !places->agentMayChange,
          "window.places: an App record on Windows, empty by default (WIN-02)");
    check(places && validate(*places, Value({{"main", {{"display", "0:0:1920:1080:96"}, {"fullScreen", false}}}}), why) &&
              !validate(*places, Value({{"main", "somewhere"}}), why),
          "a window's place is a record, never bare text: " + why);
    const auto* overrides = find("shortcuts.overrides");
    check(overrides && overrides->type == Type::Record && overrides->scope == Scope::App &&
              overrides->page == "Shortcuts" && overrides->defaultValue == Value::object() &&
              !overrides->agentMayChange,
          "shortcuts.overrides: an App record on Shortcuts, empty by default (WIN-04)");
    check(overrides &&
              validate(*overrides, Value({{"edit.redo", {"Ctrl+Y"}}, {"view.browser", Value::array()}}), why) &&
              !validate(*overrides, Value({{"edit.redo", "Ctrl+Y"}}), why),
          "an override is a list of chord texts, empty for none, never bare text: " + why);
    // ADR-0232 d1, the plan's CTL-09: the listener's three rows, off, port 0, no origins.
    const auto* enabled = find("control.enabled");
    const auto* port = find("control.port");
    const auto* origins = find("control.allowedOrigins");
    check(enabled && enabled->type == Type::Bool && enabled->defaultValue == false && enabled->page == "Control" &&
              port && port->type == Type::Int && port->defaultValue == 0 && port->min == 0 && port->max == 65535 &&
              origins && origins->type == Type::Text && origins->defaultValue == "" && !enabled->agentMayChange &&
              !port->agentMayChange && !origins->agentMayChange,
          "control.enabled off, control.port 0 (any free port), control.allowedOrigins empty; none the agent's "
          "(ADR-0232 d1)");
    check(port && !validate(*port, 65536, why), "a port above 65535 is refused: " + why);
    const auto pageList = pages();
    check(std::find(pageList.begin(), pageList.end(), "Control") != pageList.end() && pageList.back() == "Project",
          "the Control page is one of ADI's own, after Live's ten, Project still last");
}

// --- the file -------------------------------------------------------------------------------

void testStoreBasics() {
    section("the store: defaults, set, save, reload, refusals");
    adi::test::TempDirectory temp("settings", "basics");
    const auto file = temp.path() / "daw" / "settings.json";
    {
        AppSettings s(appdata::App::Daw, file);
        check(s.status() == LoadStatus::Defaults, "no file: defaults");
        check(s.get("audio.bufferSize") == 512, "the default buffer is 512 (ADR-0203)");
        std::string why;
        check(s.set("audio.bufferSize", 128, kUser, why), "set 128");
        check(!s.set("audio.bufferSize", 32, kUser, why), "32 is refused: " + why);
        check(!s.set("project.sampleRate", 44100, kUser, why) &&
                  why.find("project.setSampleRate") != std::string::npos,
              "a Project setting is refused, naming its op: " + why);
        check(!s.set("no.such", 1, kUser, why), "an unknown key from a caller is refused");
        check(s.save(why), "saved: " + why);
    }
    AppSettings again(appdata::App::Daw, file);
    check(again.status() == LoadStatus::Loaded && again.get("audio.bufferSize") == 128,
          "reloaded: 128");
    const auto doc = Value::parse(readText(file));
    check(doc.at("schema") == kSettingsSchema && doc.at("app") == "ADI",
          "the file carries its schema and its application");

    const auto d = AppSettings::forApp(appdata::App::Daw).file();
    const auto j = AppSettings::forApp(appdata::App::DJ).file();
    check((d.empty() && j.empty()) || (d != j && d.filename() == "settings.json"),
          "each application has its own file under its own config folder (ADR-0149)");
}

void testAppearanceSettings() {
    section("appearance settings: choices, defaults and persistence");
    adi::test::TempDirectory temp("settings", "appearance");
    const auto file = temp.path() / "settings.json";
    AppSettings settings(appdata::App::Daw, file);
    const auto *theme = find("lookfeel.theme");
    const auto *density = find("lookfeel.density");
    check(theme && theme->page == "Theme & Colors" && theme->agentMayChange &&
              settings.get("lookfeel.theme") == "dark" && density && density->page == "Theme & Colors" &&
              !density->agentMayChange && settings.get("lookfeel.density") == "compact",
          "appearance defaults are Dark and Compact, with only theme on the agent allowlist");
    std::string why;
    for (const char *name : {"dark", "midgrey", "light", "mixview"}) {
        check(settings.set("lookfeel.theme", name, kUser, why) &&
                  settings.set("lookfeel.density", "open", kUser, why) && settings.save(why),
              std::string("save Open density with ") + name);
        const AppSettings reopened(appdata::App::Daw, file);
        check(reopened.status() == LoadStatus::Loaded && reopened.get("lookfeel.theme") == name &&
                  reopened.get("lookfeel.density") == "open",
              std::string("reload stable values after selecting ") + name);
    }
    check(!settings.set("lookfeel.theme", "unknown", kUser, why) &&
              !settings.set("lookfeel.density", "wide", kUser, why) &&
              settings.get("lookfeel.theme") == "mixview" && settings.get("lookfeel.density") == "open",
          "invalid names preserve the selected appearance");
    const auto preset = makePreset(settings, "Mix appearance", {"Theme & Colors"});
    check(preset.values.value("lookfeel.theme", std::string{}) == "mixview" &&
              preset.values.value("lookfeel.density", std::string{}) == "open",
          "a Theme & Colors preset contains both appearance values");
    settings.resetPage("Theme & Colors", kUser);
    check(settings.get("lookfeel.theme") == "dark" && settings.get("lookfeel.density") == "compact",
          "Theme & Colors defaults restore both appearance values");

    writeText(file, R"({"schema":1,"app":"ADI","values":{"lookfeel.theme":"os"}})");
    const AppSettings legacy(appdata::App::Daw, file);
    check(legacy.get("lookfeel.theme") == "os" && legacy.get("lookfeel.density") == "compact",
          "legacy profiles keep their accepted theme key and get Compact density");
}

void testGraphWorkerPreference() {
    section("DEV-23 graph worker admission");
    const auto* row = find(kGraphWorkersKey);
    check(row && row->type == Type::Choice && row->scope == Scope::App &&
              row->page.empty() && !row->agentMayChange && row->defaultValue == "auto",
          "graph workers are an internal app preference in automatic mode by default");
    const auto pageList = pages();
    check(std::find(pageList.begin(), pageList.end(), "") == pageList.end() &&
              search(kGraphWorkersKey).empty(),
          "internal graph worker preference is outside Settings pages and Find");

    adi::test::TempDirectory temp("settings", "graph_workers");
    const auto file = temp.path() / "settings.json";
    AppSettings preferences(appdata::App::Daw, file);
    const auto automatic = preferences.get(kGraphWorkersKey);
    check(!graphWorkersEnabled(automatic, -1) && !graphWorkersEnabled(automatic, 0) &&
              !graphWorkersEnabled(automatic, 256) && !graphWorkersEnabled(automatic, 512) &&
              !graphWorkersEnabled(automatic, 1023) && graphWorkersEnabled(automatic, 1024) &&
              graphWorkersEnabled(automatic, 2048),
          "automatic policy uses the actual positive driver buffer with a 1024-frame threshold");

    std::string why;
    check(!preferences.set(kGraphWorkersKey, "always", kUser, why),
          "unrecognized worker policy is refused");
    check(preferences.set(kGraphWorkersKey, "off", kUser, why) && preferences.save(why),
          "explicit serial mode is saved");
    AppSettings reopened(appdata::App::Daw, file);
    check(reopened.get(kGraphWorkersKey) == "off" && !graphWorkersEnabled(reopened.get(kGraphWorkersKey), 2048),
          "serial override survives reopening at a large device buffer");
}

void testUnknownKeysSurvive() {
    section("a key from a newer build survives a save");
    adi::test::TempDirectory temp("settings", "unknown");
    const auto file = temp.path() / "settings.json";
    writeText(file, R"({"schema": 1, "app": "ADI", "values": {
        "audio.bufferSize": 1024, "future.meterBallistics": {"attack": 3, "release": 300}}})");
    AppSettings s(appdata::App::Daw, file);
    check(s.get("audio.bufferSize") == 1024, "the known key is read");
    check(s.get("future.meterBallistics").is_null(), "the unknown key has no meaning here");
    std::string why;
    check(s.set("lookfeel.theme", "light", kUser, why) && s.save(why), "change something else, save");
    const auto doc = Value::parse(readText(file));
    const Value kept = doc.contains("values") && doc["values"].contains("future.meterBallistics")
                           ? doc["values"]["future.meterBallistics"]
                           : Value();
    check(kept == Value({{"attack", 3}, {"release", 300}}),
          "and the newer build's key is still there, exactly");
    check(s.reset("lookfeel.theme", kUser, why) && !s.stored().contains("lookfeel.theme") &&
          s.get("lookfeel.theme") == find("lookfeel.theme")->defaultValue,
          "reset follows the registered default and removes its stored override");
    check(s.set("lookfeel.theme", "light", kUser, why), "prepare a page override again");
    s.resetPage(find("lookfeel.theme")->page, kUser);
    const auto remaining = s.stored();
    check(!remaining.contains("lookfeel.theme") && remaining.at("audio.bufferSize") == 1024 &&
          remaining.at("future.meterBallistics") == kept,
          "page reset erases its overrides and preserves other pages and unknown keys");
    check(s.save(why) && Value::parse(readText(file)).at("values") == remaining,
          "saved settings omit defaults removed by reset");

    const std::string future = R"({"schema": 3, "app": "ADI", "values": {"lookfeel.theme": "light"},
         "futureHeader": {"mustSurvive": true}})";
    writeText(file, future);
    const auto logBefore = readText(s.changeLogFile());
    AppSettings newer(appdata::App::Daw, file);
    check(newer.status() == LoadStatus::NewerSchema && newer.get("lookfeel.theme") == "light",
          "a newer schema is read");
    check(!newer.set("lookfeel.theme", "dark", kUser, why) &&
          !newer.reset("lookfeel.theme", kUser, why), "newer settings refuse mutation and reset");
    newer.resetPage("Theme & Colors", kUser);
    check(!newer.save(why) && why.find("read-only") != std::string::npos &&
          newer.get("lookfeel.theme") == "light" && readText(newer.changeLogFile()) == logBefore &&
          readText(file) == future, "newer settings and their change log stay byte-identical");

    const std::string futureShape = R"({"schema": 18446744073709551615, "app": "ADI", "values": []})";
    writeText(file, futureShape);
    AppSettings incompatible(appdata::App::Daw, file);
    check(incompatible.status() == LoadStatus::NewerSchema && !incompatible.keptAside() &&
          !incompatible.save(why) && readText(file) == futureShape,
          "a newer schema with a different shape is kept in place without narrowing its version");
}

void testAtomicSave() {
    section("atomic saves own their stage and protect a late destination");
    adi::test::TempDirectory temp("settings", "atomic-save");
    const auto file = temp.path() / "settings.json";
    const auto oldStage = temp.path() / "settings.json.tmp";
    writeText(oldStage, "another writer's temporary file");
    AppSettings settings(appdata::App::Daw, file);
    std::string why;
    check(settings.set("lookfeel.theme", "light", kUser, why) && settings.save(why),
          "save through a private stage: " + why);
    check(readText(oldStage) == "another writer's temporary file" &&
              Value::parse(readText(file)).at("values").at("lookfeel.theme") == "light",
          "the public document changes and the unrelated temporary file survives");

    const std::string replacements[] = {
        R"({"schema": 3, "app": "ADI", "values": {"future.key": 3}})",
        R"({"schema": 1, "app": "ADiJ", "values": {}})",
        "incomplete external write",
    };
    for (const auto& replacement : replacements) {
        writeText(file, replacement);
        check(!settings.save(why) && !why.empty() && readText(file) == replacement,
              "reject a late incompatible destination without changing its bytes");
    }
    bool residue = false;
    for (const auto& entry : fs::directory_iterator(temp.path())) {
        residue = residue || entry.path().filename().string().starts_with(".adi-settings-");
    }
    check(!residue, "successful and refused saves both clean their private stages");
}

void testLastGoodBackup() {
    section("reread, merge pending changes and preserve the prior good document");
    adi::test::TempDirectory temp("settings", "last-good");
    const auto file = temp.path() / "settings.json";
    const auto backup = temp.path() / "settings.json.bak";
    AppSettings store(appdata::App::Daw, file);
    std::string why;
    check(store.set("lookfeel.theme", "light", kUser, why) && store.save(why) &&
              !fs::exists(backup), "the first save has no previous version to back up");

    const std::string handEdit = R"({"schema": 1, "app": "ADI", "extra": 13, "values": {
        "lookfeel.theme": "dark", "audio.bufferSize": 256, "future.userKey": [5, 6]}})";
    writeText(file, handEdit);
    check(store.reset("lookfeel.theme", kUser, why), "queue a reset over a hand edit");
    check(fs::create_directory(backup) && !store.save(why) && readText(file) == handEdit,
          "an unavailable backup prevents replacing the current settings");
    check(fs::remove(backup) && store.save(why) && readText(backup) == handEdit,
          "retry writes the exact previous document to the backup");
    const auto merged = Value::parse(readText(file));
    const auto& values = merged.at("values");
    check(!values.contains("lookfeel.theme") && values.at("audio.bufferSize") == 256 &&
              values.at("future.userKey") == Value::array({5, 6}) && merged.at("extra") == 13 &&
              store.get("audio.bufferSize") == 256,
          "the reset wins for its key while the other manual edits are adopted");

    auto later = merged;
    later.at("values")["lookfeel.theme"] = "dark";
    writeText(file, later.dump());
    check(store.save(why) && store.get("lookfeel.theme") == "dark" &&
              readText(backup) == later.dump(),
          "a published reset does not win against a subsequent hand edit");
}

void testCorruptKeptAside() {
    section("a corrupt file is kept aside, never overwritten silently");
    adi::test::TempDirectory temp("settings", "corrupt");
    const auto file = temp.path() / "settings.json";
    const std::string broken = R"({"schema": 1, "values": {"audio.bufferSize": 128,)";
    writeText(file, broken);
    AppSettings s(appdata::App::Daw, file);
    check(s.status() == LoadStatus::CorruptKept, "reported as corrupt");
    check(s.get("audio.bufferSize") == 512, "and defaults are in use");
    check(s.keptAside() && fs::exists(*s.keptAside()) && readText(*s.keptAside()) == broken,
          "the broken file is kept, byte for byte, beside it");
    check(!fs::exists(file), "and nothing has been written in its place yet");
    std::string why;
    check(s.save(why) && fs::exists(file) && readText(*s.keptAside()) == broken,
          "a later save writes a fresh file and leaves the kept one alone");
    writeText(file, "not json");
    AppSettings second(appdata::App::Daw, file);
    check(second.keptAside() && *second.keptAside() != *s.keptAside(),
          "a second corrupt file is kept under a new name, not over the first");
}

void testApplicationsNeverShare() {
    section("ADI and ADiJ never read each other's settings (ADR-0145 d10, ADR-0190)");
    adi::test::TempDirectory temp("settings", "apps");
    const auto file = temp.path() / "settings.json";
    {
        AppSettings daw(appdata::App::Daw, file);
        std::string why;
        daw.set("lookfeel.theme", "light", kUser, why);
        daw.save(why);
    }
    const auto before = readText(file);
    AppSettings dj(appdata::App::DJ, file);
    check(dj.status() == LoadStatus::ForeignApp, "ADiJ pointed at ADI's file refuses it");
    check(dj.get("lookfeel.theme") == "dark", "and reads none of its values");
    std::string why;
    check(!dj.save(why) && readText(file) == before,
          "and never overwrites it: " + why);
}

void testChangeLog() {
    section("the settings-change log (ADR-0125 d3)");
    adi::test::TempDirectory temp("settings", "log");
    AppSettings s(appdata::App::Daw, temp.path() / "settings.json");
    std::string why;
    s.set("lookfeel.theme", "light", kUser, why);
    s.set("lookfeel.theme", "light", kUser, why);   // no change: not logged
    const auto lines = [&] {
        std::vector<Value> out;
        std::ifstream in(s.changeLogFile());
        for (std::string line; std::getline(in, line);) out.push_back(Value::parse(line));
        return out;
    };
    auto l = lines();
    check(l.size() == 1 && l[0].at("actor") == "user" && l[0].at("key") == "lookfeel.theme" &&
              l[0].at("before") == "dark" && l[0].at("after") == "light" && l[0].at("time") == kT0,
          "a person's change: time, key, before, after");
    s.setLogUserChanges(false);
    s.set("lookfeel.theme", "dark", kUser, why);
    check(lines().size() == 1, "a person's change can be left out of the log");
    check(agentSet(s, AgentTier::Apply, "lookfeel.theme", "light", "model-x 1.0", kT0 + 1).ok,
          "an agent change");
    l = lines();
    check(l.size() == 2 && l[1].at("actor") == "agent" && l[1].at("detail") == "model-x 1.0",
          "an agent's change is always logged, with the model");

    // ADR-0203: the switch is a setting, on by default (A6-20).
    s.setLogUserChanges(true);
    check(s.get("settings.logChanges") == true, "settings.logChanges is on by default");
    s.set("settings.logChanges", false, kUser, why);
    l = lines();
    check(l.size() == 3 && l[2].at("key") == "settings.logChanges" && l[2].at("after") == false,
          "the change that turns the log off is the log's last line");
    s.set("lookfeel.theme", "os", kUser, why);
    check(lines().size() == 3, "with it off a person's change is not logged");
    check(agentSet(s, AgentTier::Apply, "lookfeel.theme", "dark", "model-x 1.0", kT0 + 2).ok &&
              lines().size() == 4,
          "and the agent's still is");
}

// --- the agent's pipeline -----------------------------------------------------------------

void testAgentWhitelist() {
    section("the agent's pipeline: a whitelist, Apply tier, never the audio device (ADR-0125 d1-d2)");
    adi::test::TempDirectory temp("settings", "agent");
    AppSettings s(appdata::App::Daw, temp.path() / "settings.json");
    check(!agentSet(s, AgentTier::Propose, "lookfeel.theme", "light", "m", kT0).ok,
          "at Propose tier it changes nothing");
    check(agentSet(s, AgentTier::Apply, "lookfeel.zoomOnSelection", false, "m", kT0).ok &&
              s.get("lookfeel.zoomOnSelection") == false,
          "at Apply it may change Zoom on Selection");
    for (const char* key : {"audio.bufferSize", "audio.driverType", "audio.silentResampling",
                            "library.userLibrary", "plugins.vst3Folders", "privacy.crashReports",
                            "agent.tier", "lookfeel.language", "project.sampleRate", "no.such"}) {
        const Value v = key == std::string("audio.bufferSize") ? Value(128) : Value(true);
        const auto r = agentSet(s, AgentTier::Apply, key, v, "m", kT0);
        check(!r.ok, std::string("refused: ") + key);
    }
    check(s.get("audio.bufferSize") == 512 && s.get("agent.tier") == "propose",
          "and none of them changed");
    bool consistent = true;
    int whitelisted = 0;
    for (const auto& st : registry()) {
        if (!st.agentMayChange) continue;
        ++whitelisted;
        consistent = consistent && !agentForbidden(st);
    }
    check(whitelisted >= 5 && consistent,
          "no whitelisted setting is a path, audio, plug-in, privacy or AI setting");
}

// --- presets --------------------------------------------------------------------------------

void testPartialPreset() {
    section("presets, whole and partial: applying one changes its pages only (R-04)");
    adi::test::TempDirectory temp("settings", "preset");
    AppSettings s(appdata::App::Daw, temp.path() / "settings.json");
    std::string why;
    s.set("lookfeel.theme", "light", kUser, why);
    s.set("lookfeel.tooltipDelayMs", 700, kUser, why);
    const Preset look = makePreset(s, "My look", {"Display & Input", "Theme & Colors"});
    check(look.values.contains("lookfeel.theme") && !look.values.contains("audio.bufferSize"),
          "a Look & Feel preset holds that page's settings only");

    s.set("lookfeel.theme", "dark", kUser, why);
    s.set("lookfeel.tooltipDelayMs", 500, kUser, why);
    s.set("audio.bufferSize", 1024, kUser, why);
    const auto r = applyPreset(s, look, kUser);
    check(s.get("lookfeel.theme") == "light" && s.get("lookfeel.tooltipDelayMs") == 700,
          "applied: its page is back");
    check(s.get("audio.bufferSize") == 1024, "and the Audio page was left alone");

    // A preset file carrying a key from a page it does not hold.
    Preset forged = look;
    forged.values["audio.bufferSize"] = 64;
    s.set("lookfeel.theme", "dark", kUser, why);
    const auto r2 = applyPreset(s, forged, kUser);
    check(s.get("audio.bufferSize") == 1024 && s.get("lookfeel.theme") == "light",
          "a key from a page the preset does not hold is not applied");
    check(std::find(r2.skipped.begin(), r2.skipped.end(), "audio.bufferSize") != r2.skipped.end(),
          "and is reported as skipped");

    const auto back = presetFromJson(toJson(look), why);
    check(back && back->name == "My look" && back->pages == look.pages && back->values == look.values,
          "a preset round-trips through JSON");
    const Preset whole = makePreset(s, "Everything", pages());
    check(whole.values.contains("audio.bufferSize") && whole.values.contains("lookfeel.theme") &&
              !whole.values.contains("project.sampleRate"),
          "a whole preset holds every App setting, and no Project one");
    (void)r;
}

// --- bundles --------------------------------------------------------------------------------

Value readZipJson(const fs::path& zipFile, const char* name) {
    const std::string bytes = readText(zipFile);
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, bytes.data(), bytes.size(), 0)) return nullptr;
    std::size_t size = 0;
    void* data = mz_zip_reader_extract_file_to_heap(&zip, name, &size, 0);
    Value out = nullptr;
    if (data) {
        out = Value::parse(std::string(static_cast<const char*>(data), size), nullptr, false);
        mz_free(data);
    }
    mz_zip_reader_end(&zip);
    return out;
}

void testBundles() {
    section("settings bundles: one .zip, paths as roles, resolved again on import (R-05)");
    adi::test::TempDirectory temp("settings", "bundle");
    AppSettings from(appdata::App::Daw, temp.path() / "a" / "settings.json");
    std::string why;
    from.set("lookfeel.theme", "light", kUser, why);
    from.set("library.userLibrary", "/home/ana/Music/ADI", kUser, why);
    from.set("library.contentFolders", Value::array({"/data/samples", "/data/loops"}), kUser, why);
    from.set("files.recordFolder", "/home/ana/Music/ADI/Recordings", kUser, why);
    from.set("plugins.vst3Folders", Value::array({"/opt/vst3"}), kUser, why);
    const Preset look = makePreset(from, "Light", {"Display & Input", "Theme & Colors"});

    const auto zip = temp.path() / "settings-bundle.zip";
    const auto rep = exportBundle(from, {look}, zip);
    check(rep.ok, "exported: " + rep.why);
    const Value settingsDoc = readZipJson(zip, "settings.json");
    const Value manifest = readZipJson(zip, "manifest.json");
    // What the bundle holds, read without trusting its shape: a check below
    // that fails must fail as a check, not as an exception.
    const auto value = [&](const char* key) {
        return settingsDoc.is_object() && settingsDoc.contains("values") &&
                       settingsDoc["values"].contains(key)
                   ? settingsDoc["values"][key]
                   : Value();
    };
    check(manifest.is_object() && manifest.value("kind", "") == "adi-settings-bundle" &&
              manifest.value("app", "") == "ADI",
          "a manifest names the kind and the application");
    check(!settingsDoc.is_null() && !containsAbsolutePath(settingsDoc),
          "no absolute path anywhere in the bundle's settings");
    check(value("files.recordFolder") == "role:user library/Recordings",
          "a folder under the user library travels as that role");
    check(value("library.contentFolders") ==
              Value::array({"role:content folder 1", "role:content folder 2"}),
          "content folders travel as 'content folder N'");
    check(std::find(rep.leftOut.begin(), rep.leftOut.end(), "plugins.vst3Folders: /opt/vst3") !=
              rep.leftOut.end(),
          "a path under no role is left out and reported, not shipped");
    check(!containsAbsolutePath(readZipJson(zip, "presets/1.json")), "and none in the preset");

    // Another machine, other folders.
    AppSettings to(appdata::App::Daw, temp.path() / "b" / "settings.json");
    to.set("library.userLibrary", "/mnt/work/ADI", kUser, why);
    to.set("library.contentFolders", Value::array({"/mnt/s"}), kUser, why);
    const auto in = importBundle(zip, to, kUser);
    check(in.ok, "imported: " + in.why);
    check(to.get("lookfeel.theme") == "light", "the theme came across");
    check(to.get("files.recordFolder") == "/mnt/work/ADI/Recordings",
          "the record folder resolved against THIS machine's user library");
    check(to.get("library.userLibrary") == "/mnt/work/ADI",
          "and this machine's own user library is its own");
    check(to.get("library.contentFolders") == Value::array({"/mnt/s"}) &&
              std::find(in.unresolved.begin(), in.unresolved.end(),
                        "library.contentFolders: role:content folder 2") != in.unresolved.end(),
          "a role this machine lacks is reported, not invented");
    check(in.presets.size() == 1 && in.presets[0].name == "Light", "the preset came across");

    AppSettings dj(appdata::App::DJ, temp.path() / "c" / "settings.json");
    check(!importBundle(zip, dj, kUser).ok, "ADiJ refuses ADI's bundle");

    check(containsAbsolutePath(Value("C:\\Users\\x")) && containsAbsolutePath(Value("\\\\srv\\share")) &&
              containsAbsolutePath(Value::array({"ok", "/abs"})) && !containsAbsolutePath(Value("1/16")) &&
              !containsAbsolutePath(Value("role:user library/x")),
          "the absolute-path test knows Windows, UNC and POSIX, and not roles or '1/16'");
}

void testPortableSettingsPublication() {
    section("settings publication with unsupported lease-safe rename");
    adi::test::TempDirectory temp("settings", "portable-publication");
    const auto output = temp.path() / "settings.json";
    auto backup = output;
    backup += ".bak";
    AppSettings settings(appdata::App::Daw, output);
    const auto unsupported = [](const fs::path&, const fs::path& target) {
        return std::make_error_code(fs::exists(target) ? std::errc::operation_not_supported
                                                       : std::errc::invalid_argument);
    };
    std::string why;
    check(settings.set("lookfeel.theme", "light", kUser, why), "first portable preference is pending");
    const bool first = settings.save(why, unsupported);
    check(first && fs::is_regular_file(output), "unsupported exclusive rename allows the first whole settings save");
    if (!first) return;
    const auto firstBytes = readText(output);
    check(settings.set("lookfeel.theme", "dark", kUser, why), "second portable preference is pending");
    const bool second = settings.save(why, unsupported);
    check(second && readText(backup) == firstBytes && why.find("portable") != std::string::npos,
          "portable replacement publishes the last good backup and reports its weaker guarantee");
    if (!second) return;
    const auto secondBytes = readText(output);
    check(settings.set("lookfeel.theme", "light", kUser, why), "third portable preference is pending");
    const auto blockedBackup = [](const fs::path&, const fs::path& target) {
        if (target.extension() == ".bak") return std::make_error_code(std::errc::permission_denied);
        return std::make_error_code(std::errc::operation_not_supported);
    };
    check(!settings.save(why, blockedBackup) && readText(output) == secondBytes && readText(backup) == firstBytes,
          "permission refusal on backup leaves the main file and its previous backup intact");
    check(settings.save(why, unsupported) && readText(backup) == secondBytes && readText(output) != secondBytes,
          "a retry retains the third edit and the immediately preceding settings bytes");

    const auto stage = temp.path() / "pending-settings.json";
    writeText(stage, "staged settings replacement");
    adi::media::ReplaceHooks changed;
    changed.rename = unsupported;
    changed.validateFallback = [](const fs::path& target) -> std::error_code {
        writeText(target, "external settings revision");
        return {};
    };
    const auto conflicting = adi::media::replaceFile(stage, output, changed,
                                                    adi::media::ReplacePolicy::PortableSettings);
    check(conflicting.status == adi::media::PublishStatus::failed &&
              readText(output) == "external settings revision" && fs::is_regular_file(stage),
          "portable replacement preserves bytes changed after the destination lease was released");
    auto incomplete = secondBytes + std::string("\0later bytes", 12);
    writeText(output, incomplete);
    check(settings.set("lookfeel.theme", "dark", kUser, why) &&
              !settings.save(why, unsupported) && readText(output) == incomplete &&
              readText(backup) == secondBytes,
          "a valid JSON prefix followed by a null byte cannot become the latest good settings");
}

void testBundlePublication() {
    section("bundle export: private staging, atomic replacement and publication warnings");
    adi::test::TempDirectory temp("settings","bundle-publication");
    AppSettings from(appdata::App::Daw,temp.path()/"settings.json");
    std::string why;
    from.set("lookfeel.theme","light",kUser,why);
    const auto output=temp.path()/"bundle.zip";
    auto legacy=output;legacy+=".staging";
    const auto unrelated=temp.path()/".adi-bundle-existing";
    writeText(legacy/"keep.txt","legacy path belongs to the user");
    writeText(unrelated/"keep.txt","unrelated sibling belongs to the user");
    const auto retained=[&] {
        return readText(legacy/"keep.txt")=="legacy path belongs to the user" &&
               readText(unrelated/"keep.txt")=="unrelated sibling belongs to the user";
    };
    const auto noPrivateStage=[&] {
        for(const auto& entry:fs::directory_iterator(temp.path()))
            if(entry.path()!=unrelated && entry.path().filename().string().starts_with(".adi-bundle-"))return false;
        return true;
    };
    const auto first=exportBundle(from,{},output);
    check(first.ok && first.publication && retained() && noPrivateStage(),
          "new export leaves preexisting fixed staging and unrelated sibling trees untouched");
    const auto original=readText(output);
    check(!original.empty() && readZipJson(output,"settings.json")["values"]["lookfeel.theme"]=="light",
          "success publishes a complete readable settings archive");
    from.set("lookfeel.theme","dark",kUser,why);
    std::set<fs::path> stages;
    for(const auto* blocker:{"manifest.json","bundle.zip"}) {
        fs::path stage;
        BundleExportHooks hooks;
        hooks.stageReady=[&](const fs::path& path) {stage=path;stages.insert(path);fs::create_directory(path/blocker);};
        const auto failed=exportBundle(from,{},output,hooks);
        check(!failed.ok && !failed.publication && !failed.why.empty() && readText(output)==original &&
              !fs::exists(stage) && retained() && noPrivateStage(),
              "actual JSON/archive staging failure preserves old output and cleans only private staging");
    }
    check(stages.size()==2,"each export reserves a different private sibling stage");
    auto badPreset=makePreset(from,"invalid UTF-8",{"Display & Input","Theme & Colors"});
    badPreset.name=std::string(1,static_cast<char>(0xff));
    const auto invalidJson=exportBundle(from,{badPreset},output);
    check(!invalidJson.ok && !invalidJson.publication && readText(output)==original && retained() && noPrivateStage(),
          "serialization exception after stage creation leaves existing output intact and is reported");
    BundleExportHooks hooks;
    hooks.publication.syncFile=[](const fs::path&) {return std::make_error_code(std::errc::io_error);};
    const auto unsynced=exportBundle(from,{},output,hooks);
    check(!unsynced.ok && !unsynced.publication && unsynced.why.find("sync staging file")!=std::string::npos &&
          readText(output)==original && retained() && noPrivateStage(),
          "failed staged-file sync never truncates or deletes the existing bundle");
    hooks={};
    hooks.publication.rename=[](const fs::path&,const fs::path&) {return std::make_error_code(std::errc::permission_denied);};
    const auto refused=exportBundle(from,{},output,hooks);
    check(!refused.ok && !refused.publication && readText(output)==original && retained() && noPrivateStage(),
          "failed atomic replacement preserves old bytes without a copy fallback");
    const auto absent=temp.path()/"absent.zip";
    check(!exportBundle(from,{},absent,hooks).ok && !fs::exists(absent) && noPrivateStage(),
          "failed publication to an absent path leaves no partial final archive");
    hooks.publication.rename = [](const fs::path&, const fs::path&) {
        return std::make_error_code(std::errc::invalid_argument);
    };
    const auto portable = exportBundle(from, {}, absent, hooks);
    check(portable.ok && portable.publication &&
              readZipJson(absent, "settings.json")["values"]["lookfeel.theme"] == "dark" && noPrivateStage(),
          "unsupported no-replace rename publishes a complete bundle with an exclusive hard link");
    check(!exportBundle(from, {}, output, hooks).ok && readText(output) == original,
          "portable bundle fallback preserves an existing archive when lease-safe replacement is unavailable");
    hooks.publication.syncDirectory = [](const fs::path&) { return std::make_error_code(std::errc::io_error); };
    const auto portableWarning = exportBundle(from, {}, temp.path() / "portable-warning.zip", hooks);
    check(portableWarning.ok && portableWarning.publication && !portableWarning.publication->durabilityConfirmed &&
              !portableWarning.publication->warning.empty(),
          "a folder sync warning follows successful hard-link publication");
    const auto lateBundle = temp.path() / "late.zip";
    hooks.publication.rename = [](const fs::path&, const fs::path& target) {
        writeText(target, "external writer's archive");
        return std::make_error_code(std::errc::invalid_argument);
    };
    check(!exportBundle(from, {}, lateBundle, hooks).ok && readText(lateBundle) == "external writer's archive",
          "a target claimed before portable bundle publication stays that writer's file");
    const auto directory=temp.path()/"directory.zip";fs::create_directory(directory);
    const auto wrongType=exportBundle(from,{},directory);
    check(!wrongType.ok && !wrongType.publication && fs::is_directory(directory) && fs::is_empty(directory),
          "refused directory destination is never removed even when empty");
    std::error_code error;
    auto lease=adi::media::ProjectFileLease::openShared(output,error);
    const auto locked=exportBundle(from,{},output);
    check(lease && !locked.ok && readText(output)==original && noPrivateStage(),
          "publisher refuses an in-use destination without damaging its existing archive");
    lease.reset();
    const auto replaced=exportBundle(from,{},output);
    check(replaced.ok && replaced.publication && readText(output)!=original &&
          readZipJson(output,"settings.json")["values"]["lookfeel.theme"]=="dark" && retained() && noPrivateStage(),
          "ordinary successful export retains intended replacement semantics with a complete new archive");
    hooks={};
    hooks.publication.syncDirectory=[](const fs::path&) {return std::make_error_code(std::errc::io_error);};
    from.set("lookfeel.theme","light",kUser,why);
    const auto warning=exportBundle(from,{},output,hooks);
    check(warning.ok && warning.why.empty() && warning.publication &&
          !warning.publication->durabilityConfirmed && !warning.publication->warning.empty() &&
          readZipJson(output,"settings.json")["values"]["lookfeel.theme"]=="light" && retained() && noPrivateStage(),
          "post-publication sync warning retains success and published bytes instead of reporting a failed export");
    fs::path outerStage,innerStage;
    bool nestedOk=false,outerStillExists=false;
    hooks={};
    hooks.stageReady=[&](const fs::path& path) {
        outerStage=path;
        BundleExportHooks nested;
        nested.stageReady=[&](const fs::path& inner) {innerStage=inner;};
        nestedOk=exportBundle(from,{},temp.path()/"nested.zip",nested).ok;
        outerStillExists=fs::is_directory(path);
    };
    const auto nested=exportBundle(from,{},output,hooks);
    check(nested.ok && nestedOk && outerStillExists && outerStage!=innerStage &&
          !fs::exists(outerStage) && !fs::exists(innerStage) && retained() && noPrivateStage(),
          "overlapping exports have independent stages and cannot clean up each other's work");
}

void testBundleSchemas() {
    section("bundle import envelope gate: versions and application types before mutation");
    adi::test::TempDirectory temp("settings","bundle-schema");
    AppSettings source(appdata::App::Daw,temp.path()/"source"/"settings.json");
    std::string why;
    source.set("lookfeel.theme","light",kUser,why);
    source.set("library.userLibrary","/sender/library",kUser,why);
    source.set("files.recordFolder","/sender/library/Recordings",kUser,why);
    const auto preset=makePreset(source,"Actual v1 preset",{"Display & Input","Theme & Colors"});
    const auto exported=temp.path()/"existing-v1.zip";
    check(exportBundle(source,{preset},exported).ok,"schema cases start with an actual exported v1 archive");
    const auto originalArchive=readText(exported);
    const Value manifest=readZipJson(exported,"manifest.json");
    const Value settings=readZipJson(exported,"settings.json");
    const Value presetDocument=readZipJson(exported,"presets/1.json");
    const auto targetFile=temp.path()/"receiver"/"settings.json";
    {
        AppSettings target(appdata::App::Daw,targetFile);
        target.set("lookfeel.theme","dark",kUser,why);
        target.set("library.userLibrary","/receiver/library",kUser,why);
        check(target.save(why),"receiver has an existing persisted configuration and change log");
    }
    const auto fixture=temp.path()/"candidate.zip";
    const auto reject=[&](const std::string& label,const std::optional<std::string>& manifestText,
                          const std::optional<std::string>& settingsText) {
        const auto documents=temp.path()/"documents";
        writeText(documents/"preset.json",presetDocument.dump());
        {
            adi::media::ZipWriter zip(fixture);
            bool ok=true;
            if(manifestText) {writeText(documents/"manifest.json",*manifestText);ok=zip.addFile(documents/"manifest.json","manifest.json");}
            if(settingsText) {writeText(documents/"settings.json",*settingsText);ok=ok && zip.addFile(documents/"settings.json","settings.json");}
            if(!ok || !zip.addFile(documents/"preset.json","presets/1.json") || !zip.finish())
                throw std::runtime_error("schema archive fixture failed");
        }
        AppSettings target(appdata::App::Daw,targetFile);
        const Value before=target.stored();
        const auto diskBefore=readText(targetFile),logBefore=readText(target.changeLogFile()),inputBefore=readText(fixture);
        BundleReport report;
        bool threw=false;
        try {report=importBundle(fixture,target,kUser);} catch(...) {threw=true;}
        check(!threw && !report.ok && !report.why.empty() && report.applied==0 && report.presets.empty() &&
              report.skipped.empty() && report.unresolved.empty() && !report.publication &&
              target.stored()==before && readText(targetFile)==diskBefore &&
              readText(target.changeLogFile())==logBefore && readText(fixture)==inputBefore,
              label+": refuses without target, log, input or preset mutation");
    };
    const std::vector<Value> badSchemas={0,-1,2,std::uint64_t{0x100000001ULL},
        std::numeric_limits<std::uint64_t>::max(),std::numeric_limits<std::int64_t>::min(),
        1.0,"1",true,nullptr,Value::array(),Value::object()};
    for(const auto& schema:badSchemas) {
        auto badManifest=manifest;badManifest["schema"]=schema;
        reject("manifest schema "+schema.dump(),badManifest.dump(),settings.dump());
        auto badSettings=settings;badSettings["schema"]=schema;
        reject("settings schema "+schema.dump(),manifest.dump(),badSettings.dump());
    }
    auto missing=manifest;missing.erase("schema");
    reject("missing manifest schema",missing.dump(),settings.dump());
    missing=settings;missing.erase("schema");
    reject("missing settings schema",manifest.dump(),missing.dump());
    const std::vector<Value> wrongTypes={nullptr,true,7,1.5,Value::array(),Value::object()};
    for(const auto& value:wrongTypes) {
        auto bad=manifest;bad["kind"]=value;
        reject("manifest kind type "+value.dump(),bad.dump(),settings.dump());
        bad=manifest;bad["app"]=value;
        reject("manifest app type "+value.dump(),bad.dump(),settings.dump());
        bad=settings;bad["app"]=value;
        reject("settings app type "+value.dump(),manifest.dump(),bad.dump());
    }
    for(const auto* key:{"kind","app"}) {
        auto bad=manifest;bad.erase(key);
        reject(std::string("missing manifest ")+key,bad.dump(),settings.dump());
    }
    missing=settings;missing.erase("app");
    reject("missing settings app",manifest.dump(),missing.dump());
    auto bad=manifest;bad["kind"]="other-bundle";
    reject("foreign manifest kind",bad.dump(),settings.dump());
    bad=manifest;bad["app"]="ADiJ";
    reject("foreign manifest app",bad.dump(),settings.dump());
    bad=settings;bad["app"]="ADiJ";
    reject("manifest/settings application disagreement",manifest.dump(),bad.dump());
    const std::vector<Value> badRoots={nullptr,true,7,"document",Value::array()};
    for(const auto& root:badRoots) {
        reject("nonobject manifest "+root.dump(),root.dump(),settings.dump());
        reject("nonobject settings "+root.dump(),manifest.dump(),root.dump());
    }
    for(const auto& value:badRoots) {
        bad=settings;bad["values"]=value;
        reject("nonobject settings values "+value.dump(),manifest.dump(),bad.dump());
    }
    missing=settings;missing.erase("values");
    reject("missing settings values",manifest.dump(),missing.dump());
    reject("missing manifest entry",std::nullopt,settings.dump());
    reject("missing settings entry",manifest.dump(),std::nullopt);
    reject("malformed manifest JSON",std::string("{not json"),settings.dump());
    reject("malformed settings JSON",manifest.dump(),std::string("{not json"));

    AppSettings target(appdata::App::Daw,targetFile);
    const auto valid=importBundle(exported,target,kUser);
    check(valid.ok && valid.why.empty() && valid.applied>0 && !valid.publication &&
          target.get("lookfeel.theme")=="light" && target.get("library.userLibrary")=="/receiver/library" &&
          target.get("files.recordFolder")=="/receiver/library/Recordings" &&
          valid.presets.size()==1 && valid.presets[0].name=="Actual v1 preset" && readText(exported)==originalArchive,
          "actual exported v1 bundle still imports settings, roles and presets without changing its archive");
}


// --- the catalogue (ADR-0156) ---------------------------------------------------------------

struct CatalogueRow {
    std::string name;     // "<section> / <setting up to its first ' ('>"
    std::string status;   // DECIDED, DIRECTION, REJECTED, NOTE, BACKLOG, WISH ...
};

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\r' || s.back() == '|')) s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '|')) ++i;
    return s.substr(i);
}

/// docs/SETTINGS-CATALOGUE.md's rows, read as the file is generated: one
/// table per "## Part / section" heading, three cells a row.
std::vector<CatalogueRow> readCatalogue() {
    std::istringstream in(readText(fs::path(ADI_DOCS_DIR) / "SETTINGS-CATALOGUE.md"));
    std::vector<CatalogueRow> rows;
    std::string line, section;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();   // a CRLF checkout
        if (line.rfind("## ", 0) == 0) {
            const auto slash = line.rfind(" / ");
            section = line.substr(slash == std::string::npos ? 3 : slash + 3);
            continue;
        }
        if (line.rfind("|", 0) != 0 || line.rfind("|---", 0) == 0 || line.rfind("| Setting |", 0) == 0) continue;
        const auto first = line.find(" | ");
        const auto last = line.rfind(" | ");
        if (first == std::string::npos || last == first) continue;
        std::string cell = trim(line.substr(0, first));
        const auto paren = cell.find(" (");
        if (paren != std::string::npos) cell.resize(paren);
        rows.push_back({section + " / " + cell, trim(line.substr(last + 3))});
    }
    return rows;
}

void testWindowZoom() {
    section("interface zoom per window and per display: window.zoom (N4; ADR-0129 d3)");
    const Setting* z = find("window.zoom");
    check(z && z->type == Type::Table && z->scope == Scope::App && z->page == "Display & Input" &&
              z->section == "Display" && z->label == "Zoom Display" && z->defaultValue == Value::object(),
          "the registry row: a table on Display & Input's Display section, Live's label, empty by default");
    check(z && !z->agentMayChange, "the agent does not zoom the director's windows");
    std::string why;
    check(z && validate(*z, Value::object(), why) &&
              validate(*z, Value({{"main@0:0:1920:1080:96", 1.25}}), why),
          "an empty table and a table of zooms are legal: " + why);
    check(z && !validate(*z, 1.25, why), "a bare number is not a table: " + why);
    check(z && !validate(*z, Value({{"main@a", "big"}}), why), "a text zoom is refused: " + why);
    check(z && validate(*z, Value({{"main@a", 5.0}}), why) && !validate(*z, Value({{"main@a", 5.01}}), why) &&
              !validate(*z, Value({{"main@a", .49}}), why), "SC-583: the stored zoom ranges from 50 to 500 percent");

    adi::test::TempDirectory temp("settings", "zoom");
    const auto file = temp.path() / "settings.json";
    const std::string first = "0:0:1920:1080:96", second = "1920:0:2560:1440:144";
    {
        AppSettings s(appdata::App::Daw, file);
        check(!windowZoom(s, "main", first), "nothing kept yet: the window starts at 100 %");
        check(setWindowZoom(s, "main", first, 1.25, kUser, why), "keep the main window at 125 %: " + why);
        check(setWindowZoom(s, "main", second, 1.5, kUser, why), "and at 150 % on the second display");
        check(setWindowZoom(s, "mixer", first, 0.75, kUser, why), "the mixer window at 75 % on the first");
        check(!setWindowZoom(s, "main", first, 5.01, kUser, why), "501 % is refused: " + why);
        check(windowZoom(s, "main", first) == 1.25, "and the refusal changed nothing");
        check(windowZoom(s, "main", second) == 1.5 && windowZoom(s, "mixer", first) == 0.75,
              "each window on each display has its own zoom");
        check(s.save(why), "saved: " + why);
    }
    AppSettings again(appdata::App::Daw, file);
    check(windowZoom(again, "main", first) == 1.25 && windowZoom(again, "mixer", first) == 0.75,
          "the zooms come back after a relaunch");
    check(!windowZoom(again, "main", "0:0:3840:2160:96"), "a display not seen before starts at 100 %");
    check(again.get("window.zoom").size() == 3, "three rows in the table");
}

void testDeviceGrant() {
    section("a device's grant: kept when the setting offers it, never an error when not (ADR-0145 d5)");
    adi::test::TempDirectory temp("settings", "grant");
    AppSettings s(appdata::App::Daw, temp.path() / "settings.json");
    std::string why;
    check(s.set("audio.bufferSize", 512, kUser, why) && s.set("audio.sampleRate", 48000, kUser, why),
          "the request: 512 samples at 48 kHz");
    // WASAPI shared mode grants its period, DirectSound its own size: neither is offered.
    for (const int granted : {480, 2560}) {
        why.clear();
        const bool kept = keepGrant(s, {"WASAPI", "", "Speakers", 48000, granted}, kUser, why);
        check(kept && why.empty(), std::to_string(granted) + " granted against 512 is not an error: " + why);
        check(s.get("audio.bufferSize") == 512, "and the request stays 512 after " + std::to_string(granted));
        check(s.get("audio.outputDevice") == "Speakers" && s.get("audio.driverType") == "WASAPI",
              "the device and driver are still kept beside it");
    }
    why.clear();
    const bool rate = keepGrant(s, {"WASAPI", "", "Speakers", 32000, 480}, kUser, why);
    check(rate && why.empty() && s.get("audio.sampleRate") == 48000,
          "a rate the ladder does not offer is the same: the request stays: " + why);
    const bool offered = keepGrant(s, {"ASIO", "", "Interface", 96000, 256}, kUser, why);
    check(offered && s.get("audio.bufferSize") == 256 && s.get("audio.sampleRate") == 96000,
          "an offered grant becomes the setting (the Audio page's own change): " + why);
}

void linuxAudioBackend() {
    section("SC-393: the Linux audio backend follows the chosen driver across a restart");
    using adi::settings::driverSettingFor;
    using adi::settings::driverSettingNames;
    check(driverSettingFor("JACK") == "PipeWire/JACK" && driverSettingNames("PipeWire/JACK", "JACK") &&
              !driverSettingNames("PipeWire/JACK", "ALSA") && driverSettingNames("ALSA", "ALSA"),
          "JUCE's JACK driver and the PipeWire/JACK choice name each other");
    adi::test::TempDirectory temp("settings", "linux-backend");
    const auto file = temp.path() / "settings.json";
    AppSettings s(appdata::App::Daw, file);
    std::string why;
    for (const auto* type : {"ALSA", "JACK"}) {
        const auto name = driverSettingFor(type);
        check(keepGrant(s, {name, "", "Speakers", 48000, 512}, kUser, why) && s.save(why),
              std::string("SC-393: keep the selected ") + type + " device");
        AppSettings reopened(appdata::App::Daw, file);
        check(reopened.get("audio.linuxBackend") == name && reopened.get("audio.driverType") == name &&
                  driverSettingNames(reopened.get("audio.linuxBackend").get<std::string>(), type),
              std::string("SC-393: reopen the same Linux backend for ") + type);
    }
}

void testDriverModeKept() {
    section("SC-379: Windows Audio's mode is kept: Exclusive and Low Latency reopen as themselves");
    using adi::settings::driverSettingFor;
    using adi::settings::driverSettingNames;
    check(driverSettingFor("Windows Audio") == "WASAPI" &&
              driverSettingFor("Windows Audio (Exclusive Mode)") == "WASAPI Exclusive" &&
              driverSettingFor("Windows Audio (Low Latency Mode)") == "WASAPI Low Latency" &&
              driverSettingFor("ASIO") == "ASIO" && driverSettingFor("DirectSound") == "DirectSound",
          "each mode has a setting of its own; other types keep their names");
    const std::vector<std::string> types{"Windows Audio", "Windows Audio (Exclusive Mode)",
                                         "Windows Audio (Low Latency Mode)", "DirectSound", "ASIO"};
    for (const auto& type : types) {
        int matches = 0;
        std::string matched;
        for (const auto& candidate : types)
            if (driverSettingNames(driverSettingFor(type), candidate)) {
                ++matches;
                matched = candidate;
            }
        check(matches == 1 && matched == type, "\"" + type + "\" saved reopens as itself, and only itself");
    }
    check(driverSettingNames("WASAPI", "Windows Audio") && !driverSettingNames("WASAPI", "Windows Audio (Exclusive Mode)"),
          "an older file's \"WASAPI\" is shared mode, as it was");
    check(!driverSettingNames("", "Windows Audio"), "an empty setting names no type (the system's default)");
    adi::test::TempDirectory temp("settings", "driver-mode");
    AppSettings s(appdata::App::Daw, temp.path() / "settings.json");
    std::string why;
    for (const auto* mode : {"WASAPI Exclusive", "WASAPI Low Latency", "WASAPI"})
        check(keepGrant(s, {mode, "", "Speakers", 48000, 512}, kUser, why) && s.get("audio.driverType") == mode,
              std::string("the store keeps ") + mode + ": " + why);
}

void testDeviceUnpluggedAndBack() {
    section("SC-378: an interface unplugged keeps the user's choice, and comes back when it does");
    using adi::settings::DeviceChange;
    using adi::settings::DeviceWatch;
    using adi::settings::deviceChange;
    DeviceWatch w;
    w.chosenOutput = "Interface";
    w.chosenInput = "Interface";
    w.openOutput = "Interface";
    w.openInput = "Interface";
    w.outputs = {"Speakers", "Interface"};
    w.inputs = {"Microphone", "Interface"};
    check(deviceChange(w) == DeviceChange::Keep, "the chosen device open: its grant is kept as before");
    w.openOutput = "Speakers";
    w.openInput = "Microphone";
    w.outputs = {"Speakers"};
    w.inputs = {"Microphone"};
    check(deviceChange(w) == DeviceChange::Hold,
          "unplugged, the system's device opened in its place: the choice is held, nothing saved over it");
    w.outputs = {"Speakers", "Interface"};
    w.inputs = {"Microphone", "Interface"};
    check(deviceChange(w) == DeviceChange::Return, "plugged back: it is reopened");
    w.userChose = true;
    check(deviceChange(w) == DeviceChange::Keep, "a device the user chose on the Audio page is saved, whatever was chosen before");
    DeviceWatch system;
    system.openOutput = "Speakers";
    system.outputs = {"Speakers"};
    check(deviceChange(system) == DeviceChange::Keep, "the system's default chosen (empty): nothing to hold");
    DeviceWatch outputOnly = w;
    outputOnly.userChose = false;
    outputOnly.chosenInput.clear();
    outputOnly.outputs = {"Speakers"};
    check(deviceChange(outputOnly) == DeviceChange::Hold, "the output alone missing holds");
}

void testChannelConfig() {
    section("the channel configuration: one record per audio device, Live's Input and Output Config (N20)");
    const Setting* c = find("audio.channelConfig");
    check(c && c->type == Type::Record && c->scope == Scope::App && c->page == "Audio" &&
              c->section == "Audio Device" && c->label == "Channel Configuration" &&
              c->defaultValue == Value::object() && c->check != nullptr,
          "the registry row: a record per device on Audio's Audio Device section, Live's label, empty by default");
    check(c && agentForbidden(*c), "the agent never touches the channel configuration (the Audio page)");

    const auto d = defaultChannelConfig(4, 2);
    check(d.monoInputs.size() == 4 && d.stereoInputs.size() == 2 && d.monoOutputs.size() == 2 &&
              d.stereoOutputs.size() == 1,
          "Live's default lists every mono channel and every pair of a 4-in 2-out device");
    check(d.monoInputs[0].on && d.monoInputs[1].on && !d.monoInputs[2].on && !d.monoInputs[3].on &&
              d.stereoInputs[0].on && !d.stereoInputs[1].on && d.stereoOutputs[0].on,
          "with 1, 2 and 1/2 on and the rest off");
    check(d.activeInputs() == std::set<int>{1, 2} && d.activeOutputs() == std::set<int>{1, 2},
          "so the device opens with channels 1 and 2 on each side");
    const auto odd = defaultChannelConfig(3, 1);
    check(odd.stereoInputs.size() == 1 && odd.stereoInputs[0].left == 1 && odd.stereoOutputs.empty(),
          "an odd channel has no pair");
    check(displayName(d.monoInputs[2]) == "3 (mono)" && displayName(d.stereoInputs[1]) == "3/4 (stereo)",
          "Live's names for channels with none of their own");

    ChannelConfig mine = d;
    mine.monoInputs[0].name = "Vocal";
    mine.stereoInputs[1].on = true;
    mine.stereoInputs[1].name = "Synth";
    check(displayName(mine.monoInputs[0]) == "Vocal" && mine.activeInputs() == std::set<int>{1, 2, 3, 4},
          "a renamed channel shows its name; an enabled pair adds both its channels");
    std::string why;
    const auto back = channelConfigFromJson(toJson(mine), why);
    check(back && *back == mine, "a record round-trips through JSON: " + why);
    check(!toJson(d).at("inputs").at("mono")[0].contains("name"), "an empty name is not written");

    check(!channelConfigFromJson(Value::array(), why), "a list is not a record: " + why);
    check(!channelConfigFromJson(Value({{"inputs", toJson(d).at("inputs")}}), why), "the outputs are required: " + why);
    Value twice = toJson(d);
    twice["inputs"]["mono"].push_back({{"ch", 1}, {"on", false}});
    check(!channelConfigFromJson(twice, why) && why.find("twice") != std::string::npos, "a channel listed twice: " + why);
    Value zero = toJson(d);
    zero["outputs"]["stereo"][0]["ch"] = 0;
    check(!channelConfigFromJson(zero, why), "channels are numbered from 1: " + why);
    Value text = toJson(d);
    text["inputs"]["mono"][0]["on"] = "yes";
    check(!channelConfigFromJson(text, why), "a switch is a boolean: " + why);
    check(checkChannelConfigs(Value::object(), why) && checkChannelConfigs(Value({{"Scarlett 2i2", toJson(d)}}), why),
          "the setting: no devices, or a record per device: " + why);
    check(!checkChannelConfigs(Value({{"Scarlett 2i2", 5}}), why) && why.find("Scarlett 2i2") != std::string::npos,
          "a device's bad record is refused by the device's name: " + why);

    adi::test::TempDirectory temp("settings", "channels");
    const auto file = temp.path() / "settings.json";
    {
        AppSettings s(appdata::App::Daw, file);
        check(!channelConfig(s, "Scarlett 2i2"), "no record yet: the window starts from Live's default");
        check(setChannelConfig(s, "Scarlett 2i2", mine, kUser, why), "keep the Scarlett's record: " + why);
        check(setChannelConfig(s, "Built-in", defaultChannelConfig(2, 2), kUser, why), "and the built-in device's");
        check(!s.set("audio.channelConfig", Value({{"Scarlett 2i2", 5}}), kUser, why),
              "the store refuses a bad record through its own door: " + why);
        check(channelConfig(s, "Scarlett 2i2") == mine, "and the refusal changed nothing");
        check(s.save(why), "saved: " + why);
    }
    AppSettings again(appdata::App::Daw, file);
    const auto kept = channelConfig(again, "Scarlett 2i2");
    check(kept && *kept == mine && kept->monoInputs[0].name == "Vocal",
          "the record and its names come back after a relaunch, under the device's name");
    check(channelConfig(again, "Built-in") == defaultChannelConfig(2, 2) && !channelConfig(again, "Other"),
          "each device has its own; an unseen device has none");
}

void testCatalogue() {
    section("the catalogue: every row a setting, or deliberately absent with a reason (ADR-0156)");
    const auto rows = readCatalogue();
    check(rows.size() == 236, "the catalogue has the Settings Reference's 236 rows (v1.2), read " + std::to_string(rows.size()));

    std::map<std::string, int> inAnswered, inAbsent;
    for (const auto& a : answeredRows()) ++inAnswered[a.row];
    for (const auto& a : absentRows()) ++inAbsent[a.row];
    std::set<std::string> names;
    for (const auto& r : rows) names.insert(r.name);
    check(names.size() == rows.size(), "row names are unique: section and setting");

    std::string strays;
    for (const auto& r : rows) {
        const int n = (inAnswered.count(r.name) ? inAnswered[r.name] : 0) + (inAbsent.count(r.name) ? inAbsent[r.name] : 0);
        if (n != 1) strays += "\n        " + std::to_string(n) + "x " + r.name;
    }
    check(strays.empty(), "every catalogue row is in exactly one list, answered or absent:" + strays);
    std::string unknown;
    for (const auto& [name, n] : inAnswered) if (!names.count(name)) unknown += "\n        " + name;
    for (const auto& [name, n] : inAbsent) if (!names.count(name)) unknown += "\n        " + name;
    check(unknown.empty(), "every listed row is a row of the catalogue:" + unknown);
    check(answeredRows().size() + absentRows().size() == rows.size(),
          "answered " + std::to_string(answeredRows().size()) + " + absent " + std::to_string(absentRows().size()) + " = 236");

    std::string missingKeys;
    bool nonEmpty = true;
    for (const auto& a : answeredRows()) {
        nonEmpty = nonEmpty && !a.keys.empty();
        for (const auto& k : a.keys) if (!find(k)) missingKeys += "\n        " + k + " (" + a.row + ")";
    }
    check(nonEmpty && missingKeys.empty(), "every answered row names registry keys, and each exists:" + missingKeys);

    // The status decides which list a row may be in.
    std::map<std::string, std::string> status;
    for (const auto& r : rows) status[r.name] = r.status;
    auto word = [](const std::string& st) { return st.substr(0, st.find(' ')); };
    std::string misplaced;
    for (const auto& a : answeredRows()) {
        const auto w = word(status[a.row]);
        if (w != "DECIDED" && w != "DIRECTION") misplaced += "\n        answered but " + status[a.row] + ": " + a.row;
    }
    for (const auto& a : absentRows()) {
        const auto w = word(status[a.row]);
        const bool ok = a.kind == Absence::Rejected ? w == "REJECTED"
                      : a.kind == Absence::Note     ? w == "NOTE"
                      : a.kind == Absence::Backlog  ? w == "BACKLOG"
                      : a.kind == Absence::Wish     ? w == "WISH"
                      : (w == "DECIDED" || w == "DIRECTION");
        if (!ok || a.reason.empty()) misplaced += "\n        " + std::string(toString(a.kind)) + " but " + status[a.row] + ": " + a.row;
    }
    check(misplaced.empty(), "REJECTED, NOTE, BACKLOG and WISH rows are absent with their kind; only decided rows are 'not a setting'; every absence has a reason:" + misplaced);
    std::string answeredButNot;
    for (const auto& r : rows) {
        const auto w = word(r.status);
        if ((w == "REJECTED" || w == "NOTE" || w == "BACKLOG" || w == "WISH") && inAnswered.count(r.name))
            answeredButNot += "\n        " + r.name;
    }
    check(answeredButNot.empty(), "no REJECTED, NOTE, BACKLOG or WISH row is answered by a setting:" + answeredButNot);

    // ADR-0157: the ladder, and nothing below 44.1 kHz.
    const std::vector<Value> ladder = {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000};
    check(sampleRateLadder() == ladder, "the sample-rate ladder is 44.1/48, 88.2/96, 176.4/192, 352.8/384, 705.6/768 kHz");
    const auto* project = find("project.sampleRate");
    const auto* device = find("audio.sampleRate");
    check(project && project->type == Type::Choice && project->choices == ladder && project->defaultValue == 48000,
          "the project's rate chooser offers the ladder, 48 kHz by default (the schema's column default)");
    check(device && device->type == Type::Choice && device->choices == ladder && device->defaultValue == 44100,
          "the device's rate chooser offers the ladder, 44.1 kHz by default (ADR-0203)");
    std::string why;
    check(project && device && !validate(*project, 32000, why) && !validate(*device, 22050, why) &&
              validate(*device, 768000, why) && !validate(*device, 1536000, why),
          "nothing below 44.1 kHz and nothing above 768 kHz is offered");

    // ADR-0156: the decoder reads the Decoding Cache settings by these keys.
    const auto* maxSize = find(adi::audio::kCacheMaxSizeKey);
    const auto* minFree = find(adi::audio::kCacheMinFreeKey);
    check(maxSize && minFree && maxSize->defaultValue == adi::audio::kCacheMaxSizeMbDefault &&
              minFree->defaultValue == adi::audio::kCacheMinFreeMbDefault && maxSize->scope == Scope::App,
          "the Decoding Cache settings are the decoder's keys, with its defaults");
    Value defaults = Value::object();
    for (const auto& st : registry()) defaults[st.key] = st.defaultValue;
    const auto limits = adi::audio::limitsFromSettings(defaults);
    const adi::audio::DecodeCacheLimits builtIn;
    check(limits.maxBytes == builtIn.maxBytes && limits.minFreeBytes == builtIn.minFreeBytes,
          "the registry's defaults give the decoder its built-in limits");

    // The agent's whitelist stays what ADR-0152 marked: the catalogue adds no mark.
    int marked = 0;
    for (const auto& st : registry()) marked += st.agentMayChange ? 1 : 0;
    check(marked == 9, "the catalogue added no setting to the agent's whitelist (" + std::to_string(marked) + " marked)");
    std::printf("  %zu settings on %zu pages; %zu rows answered, %zu absent\n", registry().size(), pages().size(),
                answeredRows().size(), absentRows().size());
}

void testAnalysisCacheSettings() {
    section("the application cache reads saved byte and disk headroom preferences");
    adi::test::TempDirectory home("settings", "cache-preferences");
#if defined(_WIN32)
    if (_wputenv_s(L"ADI_HOME", home.path().wstring().c_str()) != 0)
        throw std::runtime_error("set portable app home");
#else
    if (setenv("ADI_HOME", home.path().c_str(), 1) != 0) throw std::runtime_error("set portable app home");
#endif
    const auto paths = appdata::pathsFor(appdata::App::Daw);
    const auto chosen = home.path() / "chosen cache";
    const auto chosenText = chosen.u8string();
    const auto doc = Value{{"schema", 1}, {"app", "ADI"},
        {"values", {{"cache.maxSizeMb", 1}, {"cache.minFreeSpaceMb", 0},
                    {"cache.folder", std::string(chosenText.begin(), chosenText.end())}}}};
    writeText(paths.config / "settings.json", doc.dump());
    auto settings = AppSettings::forApp(appdata::App::Daw);
    auto& cache = adi::media::defaultAnalysisCache();
    const adi::media::AnalysisIdentity identity{std::string(64, 'c'), 48000, 1, 32};
    const adi::media::AnalysisSection section{1, 0, {std::byte{1}}};
    const auto target = cache.folder() / (identity.hash + ".adia");
    std::string why;
    const auto publish = [&] {
        return cache.update(identity, "APKS", section, why) == adi::media::AnalysisCacheProblem::None;
    };
    check(cache.folder() == chosen / "analysed" && !fs::exists(chosen),
          "opening AppSettings configures the central cache without filesystem maintenance");
    check(adi::audio::defaultDecodeCache().folder() == chosen / "decoded" && !fs::exists(paths.cache),
          "analysis and decoded playback pick the same absolute configured root");
    const adi::media::AnalysisIdentity older{std::string(64, 'b'), 48000, 1, 32};
    const adi::media::AnalysisSection large{1, 0, std::vector<std::byte>(2u << 20)};
    const auto oldTarget = cache.folder() / (older.hash + ".adia");
    adi::media::AnalysisCache priorSession(cache.folder());
    if (priorSession.update(older, "APKS", large, why) != adi::media::AnalysisCacheProblem::None)
        throw std::runtime_error("seed an existing analysed cache: " + why);
    fs::last_write_time(oldTarget, fs::file_time_type::clock::now() - std::chrono::hours(1));
    check(cache.read(older) && fs::exists(oldTarget), "the first warm read can serve an existing analysis without inventory");
    check(publish() && fs::exists(target) && !fs::exists(oldTarget),
          "a one-megabyte limit loaded at startup evicts a real two-megabyte record on publication");
    const auto refuse = [](const fs::path&, const fs::path&) {
        return std::make_error_code(std::errc::permission_denied);
    };
    check(settings.set(adi::audio::kCacheMaxSizeKey, 0, kUser, why) && !settings.save(why, refuse) &&
              cache.read(identity) && fs::exists(target),
          "a failed settings save does not apply the proposed policy");
    check(settings.save(why) && fs::exists(target) && cache.read(identity) && !fs::exists(target),
          "a committed preference waits for the next cache read before evicting its stored analysis");
    check(settings.set(adi::audio::kCacheMaxSizeKey, 1, kUser, why) && settings.save(why) && publish() && fs::exists(target),
          "a successful preference increase permits the next normal publication to cache the result");
    check(settings.set("cache.folder", "", kUser, why) && settings.save(why) &&
              cache.folder() == chosen / "analysed" && adi::audio::defaultDecodeCache().folder() == chosen / "decoded",
          "a saved folder preference takes effect at next startup while current cache paths remain valid");
}


void testDefaultTimeSignatureValidation() {
    section("SC-08: music.defaultTimeSignature validation");
    adi::test::TempDirectory temp("settings", "default_time_sig");
    AppSettings settings(appdata::App::Daw, temp.path() / "settings.json");
    std::string why;
    for (const char *valid : {"4/4", "3/4", "7/8", "12/8", "5/16", "6/2", "2/1", " 7 / 8 "}) {
        check(settings.set("music.defaultTimeSignature", valid, {}, why),
              std::string("SC-08: accepts valid time signature ") + valid);
    }
    for (const char *invalid : {"", "abc", "0/4", "4/0", "4/3", "100/4", "4", "4/4/4", "-3/4"}) {
        why.clear();
        check(!settings.set("music.defaultTimeSignature", invalid, {}, why) && !why.empty(),
              std::string("SC-08: refuses invalid time signature ") + invalid);
    }
}

void testConcurrentInstancesMergeAndRetry() {
    section("two ADI instances merge map-valued settings and retry save conflicts");
    adi::test::TempDirectory temp("settings", "multi-instance");
    const auto file = temp.path() / "settings.json";
    std::string why;
    {
        AppSettings seed(appdata::App::Daw, file);
        Value overrides = {{"edit.copy", Value::array({"Cmd+Alt+C"})}};
        Value ports = {{"in:initial", {{"track", true}, {"name", "Init"}}}};
        check(seed.set("shortcuts.overrides", overrides, kUser, why) &&
                  seed.set("midi.ports", ports, kUser, why) && seed.save(why),
              "seed shared settings file");
    }
    AppSettings copyA(appdata::App::Daw, file);
    AppSettings copyB(appdata::App::Daw, file);
    auto aKeys = copyA.get("shortcuts.overrides");
    aKeys["edit.undo"] = Value::array({"Cmd+Alt+Z"});
    auto aPorts = copyA.get("midi.ports");
    aPorts["in:port-a"] = {{"track", true}, {"remote", true}, {"name", "Keys A"}};
    check(copyA.set("shortcuts.overrides", aKeys, kUser, why) &&
              copyA.set("midi.ports", aPorts, kUser, why) && copyA.save(why),
          "first instance saves its shortcut and MIDI port edits");
    auto bKeys = copyB.get("shortcuts.overrides");
    bKeys.erase("edit.copy");
    bKeys["view.browser"] = Value::array({"F5"});
    auto bPorts = copyB.get("midi.ports");
    bPorts["in:port-b"] = {{"track", true}, {"name", "Pads B"}};
    check(copyB.set("shortcuts.overrides", bKeys, kUser, why) &&
              copyB.set("midi.ports", bPorts, kUser, why) && copyB.save(why),
          "second instance saves sibling shortcut and MIDI port edits");
    AppSettings reloaded(appdata::App::Daw, file);
    const auto finalKeys = reloaded.get("shortcuts.overrides");
    const auto finalPorts = reloaded.get("midi.ports");
    check(!finalKeys.contains("edit.copy") &&
              finalKeys.contains("edit.undo") && finalKeys.at("edit.undo") == Value::array({"Cmd+Alt+Z"}) &&
              finalKeys.contains("view.browser") && finalKeys.at("view.browser") == Value::array({"F5"}),
          "both instances' shortcut overrides survive while an explicit deletion still applies");
    check(finalPorts.contains("in:port-a") && finalPorts.at("in:port-a").at("remote") == true &&
              finalPorts.contains("in:port-b") && finalPorts.at("in:port-b").at("track") == true,
          "both instances' MIDI port switches survive without clobbering each other");
    const auto channels = toJson(defaultChannelConfig(2, 2));
    check(copyA.set("audio.channelConfig", Value{{"First", channels}}, kUser, why) &&
              copyB.set("audio.channelConfig", Value{{"Second", channels}}, kUser, why) &&
              copyA.set("window.zoom", Value{{"main@a", 1.25}}, kUser, why) &&
              copyB.set("window.zoom", Value{{"main@b", 1.5}}, kUser, why) &&
              copyA.save(why) && copyB.save(why), "save channel and zoom edits from both instances");
    AppSettings both(appdata::App::Daw, file);
    check(both.get("audio.channelConfig") == Value{{"First", channels}, {"Second", channels}} &&
              both.get("window.zoom") == Value{{"main@a", 1.25}, {"main@b", 1.5}},
          "SC-1024: retain the channel records and zoom levels for both devices and displays");
    auto zoom = both.get("window.zoom");
    zoom["main@c"] = 1.1;
    check(copyA.reset("window.zoom", kUser, why) && copyA.save(why) &&
              both.set("window.zoom", zoom, kUser, why) && both.save(why) &&
              both.get("window.zoom") == Value{{"main@c", 1.1}},
          "SC-1024: adding one display after a concurrent reset does not resurrect stale zoom levels");
    {
        AppSettings winA(appdata::App::Daw, file);
        AppSettings winB(appdata::App::Daw, file);
        check(winA.set("window.places", Value{{"settings", {{"rect", Value::array({10, 20, 560, 680})}}}}, kUser, why) &&
                  winA.set(kBrowserFavoriteMarksKey, Value{{"sample:alpha", 1}}, kUser, why) &&
                  winA.set(kBrowserLabelsKey, Value{{"label:red", {{"name", "Drums"}, {"hidden", false}}}}, kUser, why) &&
                  winA.save(why),
              "SC-2001: first instance saves window placement, browser favorite mark and label");
        check(winB.set("window.places", Value{{"mixView", {{"rect", Value::array({40, 50, 900, 600})}}}}, kUser, why) &&
                  winB.set(kBrowserFavoriteMarksKey, Value{{"sample:beta", 2}}, kUser, why) &&
                  winB.set(kBrowserLabelsKey, Value{{"label:blue", {{"name", "Synths"}, {"hidden", true}}}}, kUser, why) &&
                  winB.save(why),
              "SC-2001: second instance saves sibling window placement, browser favorite mark and label");
        AppSettings mergedMaps(appdata::App::Daw, file);
        check(mergedMaps.get("window.places").contains("settings") &&
                  mergedMaps.get("window.places").contains("mixView") &&
                  mergedMaps.get(kBrowserFavoriteMarksKey) == Value{{"sample:alpha", 1}, {"sample:beta", 2}} &&
                  mergedMaps.get(kBrowserLabelsKey).contains("label:red") &&
                  mergedMaps.get(kBrowserLabelsKey).contains("label:blue"),
              "SC-2001: concurrent saves merge window.places, browser.favoriteMarks and browser.labels without clobbering");
    }
    // A one-shot concurrent write during backup/publish retries and merges both edits.
    static fs::path raceTarget;
    static int raceHits = 0;
    raceTarget = file;
    raceHits = 0;
    const auto racyRename = [](const fs::path& src, const fs::path& dst) -> std::error_code {
        if (dst.extension() == ".bak" && raceHits++ == 0) {
            auto doc = Value::parse(readText(raceTarget));
            doc["values"]["lookfeel.theme"] = "light";
            writeText(raceTarget, doc.dump(2) + '\n');
        }
        return adi::media::renameReplacing(src, dst);
    };
    check(copyA.set("audio.bufferSize", 256, kUser, why) && copyA.save(why, racyRename) &&
              raceHits >= 2,
          "concurrent settings change during save retries and succeeds");
    AppSettings afterRace(appdata::App::Daw, file);
    check(afterRace.get("audio.bufferSize") == 256 && afterRace.get("lookfeel.theme") == "light",
          "retried save keeps both the concurrent write and this instance's change");
    // Real exclusive-lease contention from a second writer retries with backoff and succeeds.
    static std::shared_ptr<adi::media::ProjectFileLease> heldLease;
    static int leaseWaits = 0;
    std::error_code leaseErr;
    heldLease = adi::media::ProjectFileLease::openExclusive(file, leaseErr);
    leaseWaits = 0;
    check(heldLease != nullptr, "acquire exclusive lease on settings file to simulate concurrent writer");
    const auto releaseOnBackoff = [](unsigned) {
        ++leaseWaits;
        heldLease.reset();
    };
    const bool savedAfterLease =
        copyA.set("audio.bufferSize", 512, kUser, why) && copyA.save(why, nullptr, releaseOnBackoff);
    heldLease.reset();
    check(savedAfterLease && leaseWaits == 1,
          "settings save retries deterministically past exclusive lease contention without sleeping");
    AppSettings afterLease(appdata::App::Daw, file);
    check(afterLease.get("audio.bufferSize") == 512,
          "settings save writes its updated value once the concurrent lease releases");
#if defined(_WIN32)
    // A transient non-shared reader/writer (Windows ERROR_SHARING_VIOLATION) retries with backoff.
    static int sharingWaits = 0;
    static HANDLE heldSharing = INVALID_HANDLE_VALUE;
    sharingWaits = 0;
    heldSharing = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const bool acquiredContention = heldSharing != INVALID_HANDLE_VALUE;
    const auto releaseSharing = [](unsigned) {
        ++sharingWaits;
        if (heldSharing != INVALID_HANDLE_VALUE) {
            CloseHandle(heldSharing);
            heldSharing = INVALID_HANDLE_VALUE;
        }
    };
    const bool savedAfterSharing = acquiredContention &&
        copyA.set("audio.bufferSize", 1024, kUser, why) && copyA.save(why, nullptr, releaseSharing);
    if (heldSharing != INVALID_HANDLE_VALUE) {
        CloseHandle(heldSharing);
        heldSharing = INVALID_HANDLE_VALUE;
    }
    AppSettings afterSharing(appdata::App::Daw, file);
    check(savedAfterSharing && sharingWaits == 1 && afterSharing.get("audio.bufferSize") == 1024,
          "SC-2002: settings save backs off and succeeds past transient Windows sharing contention");
#endif
}

void exportLoudnessPreferences() {
    adi::test::TempDirectory dir("settings", "export-loudness");
    AppSettings settings(appdata::App::Daw, dir.path() / "export.json");
    settings.setLogUserChanges(false);
    adi::ui::ExportPreferences prefs;
    adi::ui::ExportChoices range;
    std::string why;
    const auto matches = [](const auto& c, double target, double ceiling) {
        return c.normalize && c.normalization.mode == adi::render::NormalizeMode::Loudness &&
               c.normalization.targetLufs == target && c.normalization.truePeakCeilingDb == ceiling;
    };
    for (const bool configured : {false, true}) {
        if (configured)
            check(settings.set("export.normalize", "loudness", {}, why), "change the export default to Loudness");
        auto dialog = prefs.open(range, settings);
        check(configured ? matches(dialog, -14, -1) : !dialog.normalize, "honor initial and changed defaults");
        dialog.normalize = true;
        dialog.normalization = {adi::render::NormalizeMode::Loudness, -16, -2};
        prefs.remember(dialog);
        range.startTicks += 100;
        range.lengthTicks += 200;
        const auto reopened = prefs.open(range, settings);
        check(matches(reopened, -16, -2) && reopened.startTicks == range.startTicks &&
                  reopened.lengthTicks == range.lengthTicks, "reopening Export keeps loudness and uses the new range");
    }
    check(settings.set("export.loudnessTargetLufs", -23.0, {}, why) && matches(prefs.open(range, settings), -23, -1),
          "a changed loudness target takes effect on the next open");
    check(settings.set("export.truePeakCeilingDb", -1.5, {}, why) && matches(prefs.open(range, settings), -23, -1.5),
          "a changed true peak ceiling takes effect on the next open");
}
int runAll() {
    exportLoudnessPreferences();
    std::printf("adi_settings_tests -- ADR-0125, ADR-0127 d5, ADR-0145, ADR-0152, ADR-0203, ADR-0214, ADR-0232\n\n");
    testRegistry();
    testRulings();
    testMidiClockSyncDelay();
    testM0Records();
    testCatalogue();
    testStoreBasics();
    testAppearanceSettings();
    testGraphWorkerPreference();
    testUnknownKeysSurvive();
    testAtomicSave();
    testLastGoodBackup();
    testCorruptKeptAside();
    testApplicationsNeverShare();
    testChangeLog();
    testWindowZoom();
    testChannelConfig();
    testDeviceGrant();
    linuxAudioBackend();
    testDriverModeKept();
    testDeviceUnpluggedAndBack();
    testAgentWhitelist();
    testPartialPreset();
    testBundles();
    testPortableSettingsPublication();
    testBundlePublication();
    testBundleSchemas();
    testAnalysisCacheSettings();
    testDefaultTimeSignatureValidation();
    testConcurrentInstancesMergeAndRetry();
    std::printf("\n%s -- %d checks, %d failure(s)\n", g_failures ? "FAILED" : "PASS", g_checks,
                g_failures);
    return g_failures ? 1 : 0;
}

}  // namespace

int main() {
    // Unbuffered, so the last line before a crash survives (see test_history).
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        return runAll();
    } catch (const std::exception& e) {
        std::printf("\nFAILED -- exception escaped: %s\n", e.what());
        return 1;
    }
}
