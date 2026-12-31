// SPDX-License-Identifier: GPL-3.0-or-later

#include "adi/settings/registry.hpp"

#include "adi/settings/channel_config.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace adi::settings {
namespace {

// Keep the existing Track default for new inputs until Live reading R17.
constexpr bool kDefaultTrackOnForNewMidiInputs = false;

Setting make(std::string key, Type type, std::string page, std::string label, std::string help,
             Value dflt, bool agent = false) {
    Setting s;
    s.key = std::move(key);
    s.type = type;
    s.page = std::move(page);
    s.label = std::move(label);
    s.help = std::move(help);
    s.defaultValue = std::move(dflt);
    s.agentMayChange = agent;
    return s;
}

Setting choice(std::string key, std::string page, std::string label, std::string help,
               std::vector<Value> choices, Value dflt, bool agent = false) {
    Setting s = make(std::move(key), Type::Choice, std::move(page), std::move(label),
                     std::move(help), std::move(dflt), agent);
    s.choices = std::move(choices);
    return s;
}

Setting ranged(std::string key, Type type, std::string page, std::string label, std::string help,
               Value dflt, double lo, double hi, bool agent = false) {
    Setting s = make(std::move(key), type, std::move(page), std::move(label), std::move(help),
                     std::move(dflt), agent);
    s.min = lo;
    s.max = hi;
    return s;
}

Setting project(std::string key, Type type, std::string label, std::string help, Value dflt,
                std::string op) {
    Setting s = make(std::move(key), type, "Project", std::move(label), std::move(help),
                     std::move(dflt));
    s.scope = Scope::Project;
    s.op = std::move(op);
    return s;
}

Setting device(std::string key, Type type, std::string page, std::string label, std::string help,
               Value dflt, std::vector<Value> choices = {}) {
    Setting s = make(std::move(key), type, std::move(page), std::move(label), std::move(help),
                     std::move(dflt));
    s.scope = Scope::Device;
    s.choices = std::move(choices);
    return s;
}

// The Record rows of the plan's R-e (`docs/PLAN.md` M0, §6.2), each with its shape check as
// audio.channelConfig has (N20): the registry refuses a row of the wrong shape and nothing more;
// the fields themselves belong to the window that writes them.

// WIN-02 (ADR-0063 d2; ADR-0180 d3, d7): one record per window, where it reopens.
bool checkWindowPlaces(const Value& table, std::string& why) {
    for (const auto& [window, place] : table.items()) {
        if (!place.is_object()) {
            why = "window.places[" + window + "] takes a record";
            return false;
        }
    }
    return true;
}

// WIN-04 (ADR-0180 d6): a command's stable id mapped to its canonical chord texts, [] for none.
bool checkShortcutOverrides(const Value& table, std::string& why) {
    for (const auto& [command, chords] : table.items()) {
        if (!chords.is_array() ||
            !std::all_of(chords.begin(), chords.end(), [](const Value& c) { return c.is_string(); })) {
            why = "shortcuts.overrides[" + command + "] takes a list of chord texts";
            return false;
        }
    }
    return true;
}

// SRF-05: the home of the per-port rows `midi.port.*`. One record per port under its identifier;
// every field is a midi.port.* row and is validated by it.
bool checkMidiPorts(const Value& table, std::string& why) {
    for (const auto& [port, fields] : table.items()) {
        if (!fields.is_object()) {
            why = "midi.ports[" + port + "] takes a record";
            return false;
        }
        for (const auto& [field, v] : fields.items()) {
            const Setting* row = adi::settings::find("midi.port." + field);
            if (!row) {
                why = "midi.ports[" + port + "] has no field named '" + field + "'";
                return false;
            }
            std::string inner;
            if (!adi::settings::validate(*row, v, inner)) {
                why = "midi.ports[" + port + "]: " + inner;
                return false;
            }
        }
    }
    return true;
}

// Live's sections within its tabs (Live 12 manual 2.3; the Audio sections as Live 11 shows them,
// collab/window/parity-settings.md row 4). A setting Live has sits in Live's section; ADI's own
// settings on a Live tab have none and follow Live's sections there, in the tab's own group
// (Zoom on Selection, the tooltips and the knob, slider and value-box modes: Live 12 manual 2.3.1
// lists none of them in its sections). A key not listed has no section.
void liveSections(std::vector<Setting>& r) {
    static const std::vector<std::pair<const char*, const char*>> table = {
        // Display & Input
        {"lookfeel.language", "Display"},
        {"window.gpuRenderer", "Display"},
        {"window.allowMultipleInstances", "Display"},
        {"window.zoom", "Display"},
        {"lookfeel.focusOutline", "Display Options"},
        {"lookfeel.scrollBars", "Display Options"},
        {"lookfeel.followMode", "Display Options"},
        {"lookfeel.followPlayhead", "Display Options"},
        {"lookfeel.showLabels", "Display Options"},
        {"lookfeel.showInfoView", "Display Options"},
        {"lookfeel.tabMovesFocus", "Navigation and Keyboard"},
        {"lookfeel.wrapTabNavigation", "Navigation and Keyboard"},
        {"editing.arrowKeysMoveClips", "Navigation and Keyboard"},
        {"lookfeel.penTabletMode", "Mouse and Pen Input"},
        {"lookfeel.permanentScrubAreas", "Mouse and Pen Input"},
        {"editing.drawPitchLock", "Mouse and Pen Input"},
        {"lookfeel.wheelChangesParameters", "Mouse and Pen Input"},
        // Theme & Colors
        {"lookfeel.theme", "Theme"},
        {"lookfeel.density", "Theme"},
        {"lookfeel.paletteTone", "Theme"},
        {"lookfeel.contrast", "Theme"},
        {"lookfeel.gridIntensity", "Customization"},
        {"lookfeel.brightness", "Customization"},
        {"lookfeel.colorIntensity", "Customization"},
        {"lookfeel.hue", "Customization"},
        {"lookfeel.autoTrackColor", "Track and Clip Colors"},
        {"lookfeel.clipColor", "Track and Clip Colors"},
        {"lookfeel.accentColor", "Track and Clip Colors"},
        // Audio
        {"audio.driverType", "Audio Device"},
        {"audio.inputDevice", "Audio Device"},
        {"audio.outputDevice", "Audio Device"},
        {"audio.channelConfig", "Audio Device"},
        {"audio.outputRoles", "Audio Device"},
        {"audio.sampleRate", "Sample Rate"},
        {"project.sampleRate", "Sample Rate"},
        {"audio.srcQuality", "Sample Rate"},
        {"audio.silentResampling", "Sample Rate"},
        {"audio.bufferSize", "Latency"},
        {"audio.driverErrorCompensationMs", "Latency"},
        {"audio.testTone", "Test"},
        {"audio.testToneVolumeDb", "Test"},
        {"audio.testToneFrequencyHz", "Test"},
        {"audio.cpuSimulatorPercent", "Test"},
        // Link (ADR-0203 d11: PTP beside Link; the LAN audio node, named as not Link Audio)
        {"sync.showLinkToggle", "Link"},
        {"sync.linkStartStopSync", "Link"},
        {"sync.ptpEnabled", "PTP"},
        {"sync.ptpDomain", "PTP"},
        {"sync.ptpAdapters", "PTP"},
        {"sync.ptpGrandmasters", "PTP"},
        {"sync.lanJitterBufferMs", "LAN Audio (not Link Audio)"},
        {"sync.lanCodec", "LAN Audio (not Link Audio)"},
        {"sync.lanBitrateKbps", "LAN Audio (not Link Audio)"},
        // Tempo & MIDI
        {"midi.controlSurfaceScripts", "Control Surface"},
        {"midi.autoAddControllers", "Control Surface"},
        {"midi.takeoverMode", "Control Surface"},
        {"midi.ports", "MIDI Ports"},
        {kNewMidiInputTrackKey, "MIDI Ports"},
        // File & Folder
        {"files.sampleEditor", "Sample Editor"},
        {"files.sampleEditorOpens", "Sample Editor"},
        {"cache.maxSizeMb", "Decoding Cache"},
        {"cache.minFreeSpaceMb", "Decoding Cache"},
        {"cache.folder", "Decoding Cache"},
        // Plug-Ins
        {"plugins.useVst3SystemFolders", "Plug-In Sources"},
        {"plugins.vst3Folders", "Plug-In Sources"},
        {"plugins.clapFolders", "Plug-In Sources"},
        {"plugins.lv2Folders", "Plug-In Sources"},
        {"plugins.preferClap", "Plug-In Sources"},
        {"plugins.autoOpenWindows", "Plug-In Windows"},
        {"plugins.multipleWindows", "Plug-In Windows"},
        {"plugins.autoHideWindows", "Plug-In Windows"},
        {"plugins.editorsAlwaysOnTop", "Plug-In Windows"},
        {"plugins.windowScale", "Plug-In Windows"},
        // Record, Warp & Launch
        {"record.bitDepth", "Record"},
        {"record.writeBext", "Record"},
        {"record.writeIxml", "Record"},
        {"record.exclusiveArm", "Record"},
        {"record.exclusiveSolo", "Record"},
        {"record.clipUpdateRate", "Record"},
        {"record.quantize", "Record"},
        {"record.retrospectiveSeconds", "Record"},
        {"record.autoArmOnSelect", "Record"},
        {"record.discardIncompleteTakes", "Record"},
        {"record.completeTakePercent", "Record"},
        {"record.snapMidiPartsToBars", "Record"},
        {"audio.keepMonitoringLatency", "Record"},
        {"record.shortSampleMode", "Warp/Fades"},
        {"record.importAutoWarp", "Warp/Fades"},
        {"record.defaultWarpMode", "Warp/Fades"},
        {"record.importEdgeFades", "Warp/Fades"},
        {"record.warpDetectTempoChanges", "Warp/Fades"},
        {"record.warpInsertFrom", "Warp/Fades"},
        {"record.startPlaybackWithRecord", "Launch"},
        {"record.startPlaybackWithTapTempo", "Launch"},
        // Licenses & Updates (ADR-0203 d11: Privacy is a group of it)
        {"privacy.diagnosticLog", "Privacy"},
        {"privacy.crashReports", "Privacy"},
        {"privacy.usageStatistics", "Privacy"},
        {"settings.logChanges", "Privacy"},
    };
    for (auto& s : r) {
        if (s.key.rfind("midi.port.", 0) == 0) s.section = "MIDI Ports";
        if (s.key.rfind("lookfeel.trackColor.", 0) == 0) s.section = "Track and Clip Colors";
    }
    for (const auto& [key, section] : table) {
        const auto at = std::find_if(r.begin(), r.end(), [key = key](const Setting& s) { return s.key == key; });
        if (at != r.end()) at->section = section;
    }
}

// ADR-0156: every row of docs/SETTINGS-CATALOGUE.md that is a setting ADI has.
// catalogue.cpp says which row each key answers, and why the others are absent.
void catalogueSettings(std::vector<Setting>& r) {
    const std::string di = "Display & Input";
    const std::string tc = "Theme & Colors";
    // --- Display & Input (catalogue II §1) ----------------------------------------------------
    r.push_back(make("window.gpuRenderer", Type::Bool, di, "Enable GPU Renderer",
                     "Use the native accelerated renderer for the main window when available.", false));
    r.push_back(make("window.allowMultipleInstances", Type::Bool, di, "Allow Multiple Instances",
                     "Open a separate copy of ADI on the next launch.", false));
    r.push_back(make("lookfeel.focusOutline", Type::Bool, di, "Outline View in Focus",
                     "Outline the view that has keyboard focus, with the view indicator of ADR-0112.", true));
    r.push_back(choice("lookfeel.scrollBars", di, "Scroll bars", "Show scroll bars always, or only on hover.",
                       {"always", "hover"}, "always"));
    r.push_back(choice("lookfeel.followMode", di, "Follow Behavior",
                       "How a view follows the playhead: by page or by scrolling, per view "
                       "(Bitwig's playhead follow mode).",
                       {"page", "scroll"}, "page"));
    r.push_back(make("lookfeel.showLabels", Type::Bool, di, "Show User Interface Labels",
                     "Show the labels beside controls.", true));
    r.push_back(make("lookfeel.tabMovesFocus", Type::Bool, di, "Use Tab Key to Move Focus",
                     "The Tab key moves keyboard focus between controls.", false));
    r.push_back(make("lookfeel.wrapTabNavigation", Type::Bool, di, "Wrap Tab Navigation",
                     "Tab from the last control returns to the first.", true));
    r.push_back(make("editing.arrowKeysMoveClips", Type::Bool, di, "Move Clips with Arrow Keys",
                     "The arrow keys move the selected clips, not only the selection.", true));
    r.push_back(make("lookfeel.penTabletMode", Type::Bool, di, "Pen Tablet Mode",
                     "Absolute pen input; the cursor is not repositioned while a knob moves "
                     "(REAPER's pen-safe mode, folded in).",
                     false));
    r.push_back(make("lookfeel.permanentScrubAreas", Type::Bool, di, "Permanent Scrub Areas",
                     "Clicking in the scrub area above a track always scrubs.", true));
    r.push_back(make("editing.drawPitchLock", Type::Bool, di, "Draw Mode with Pitch Lock",
                     "Draw Mode draws on the key a stroke began on; off, a stroke draws a melody "
                     "freehand across the keys. Alt draws the other way (Live 12 manual 10.4.1).",
                     false));
    r.push_back(choice("lookfeel.valueBoxMode", di, "Value box",
                       "A value box edits by dragging, or opens its text on click (R-09). Live's is drag.",
                       {"drag", "text"}, "drag"));
    r.push_back(choice("lookfeel.sliderMode", di, "Slider mode",
                       "How a slider takes a click: jump to it, touch, ramp or relative (R-09).",
                       {"jump", "touch", "ramp", "relative"}, "jump"));
    r.push_back(choice("lookfeel.wheelChangesParameters", di, "Mouse wheel changes parameters",
                       "Whether the mouse wheel moves a control under it. Never, as Live: the "
                       "wheel only scrolls (ADR-0203). Cubase's three-way choice stays: not in "
                       "scrollable areas, or always.",
                       {"never", "notInScrollableAreas", "always"}, "never"));
    r.push_back(make("lookfeel.showTooltips", Type::Bool, di, "Floating tooltips",
                     "Show floating tooltips after the delay; the Info View is instant (ADR-0131).", true));

    // --- Theme & Colors (catalogue II §2) -----------------------------------------------------
    r.push_back(choice("lookfeel.paletteTone", tc, "Palette tone", "The theme's tone.",
                       {"neutral", "cool", "warm"}, "neutral"));
    r.push_back(ranged("lookfeel.contrast", Type::Int, tc, "Contrast",
                       "Raise the contrast of text and controls. 0 keeps the original theme, 100 gives high contrast.",
                       0, 0, 100));
    r.push_back(ranged("lookfeel.gridIntensity", Type::Int, tc, "Grid Line Intensity",
                       "How strongly grid lines are drawn.", 50, 0, 100));
    r.push_back(ranged("lookfeel.brightness", Type::Int, tc, "Brightness", "Interface brightness.", 50, 0, 100));
    r.push_back(ranged("lookfeel.colorIntensity", Type::Int, tc, "Color Intensity",
                       "Saturation of track and clip colours.", 50, 0, 100));
    r.push_back(ranged("lookfeel.hue", Type::Int, tc, "Hue", "Rotates the theme's hues, in degrees.", 0, -180, 180));
    r.push_back(make("lookfeel.autoTrackColor", Type::Bool, tc, "Auto-Assign Track Colors",
                     "Live's switch: a new track takes the previous track's colour plus one; off: "
                     "the default colour (ADR-0203).",
                     true));
    r.push_back(choice("lookfeel.clipColor", tc, "Clip Color", "New clips take the track's colour, or a random one.",
                       {"track", "random"}, "track"));
    r.push_back(make("lookfeel.accentColor", Type::Text, tc, "Accent colour",
                     "One colour that marks the selection (Cubase). Empty: the theme's own.", ""));
    for (const char* kind : {"audio", "midi", "instrument", "group", "return", "master", "vca"})
        r.push_back(make(std::string("lookfeel.trackColor.") + kind, Type::Text, tc,
                         std::string("Default colour: ") + kind + " tracks",
                         "The colour a new track of this kind gets (Cubase). Empty: the theme's.", ""));
    r.push_back(make("lookfeel.waveformPerceptual", Type::Bool, tc, "Perceptual waveforms",
                     "Draw waveforms on a perceptual scale (Bitwig).", false));
    r.push_back(ranged("lookfeel.waveformBrightness", Type::Int, tc, "Waveform brightness",
                       "Brightness of waveforms in clips (Cubase).", 50, 0, 100));
    r.push_back(choice("lookfeel.showVolumeCurves", tc, "Event volume curves",
                       "Show a clip's volume curve always or on hover (ADR-0115).", {"always", "hover"}, "hover"));
    r.push_back(choice("lookfeel.showFades", tc, "Fades", "Show clip fades always or on hover (ADR-0115).",
                       {"always", "hover"}, "always"));
    r.push_back(choice("lookfeel.volumeHandle", tc, "Clip volume handle",
                       "Show the clip volume handle always, never or on hover (ADR-0115).",
                       {"always", "never", "hover"}, "hover"));
    r.push_back(ranged("lookfeel.meterPeakHoldMs", Type::Int, tc, "Meter peak hold time",
                       "Milliseconds a peak is held (R-10).", 1500, 0, 30000));
    r.push_back(ranged("lookfeel.meterDecayDbPerSecond", Type::Real, tc, "Meter fall-back rate",
                       "How fast a meter falls, in dB per second (R-10).", 20.0, 1, 200));
    r.push_back(make("lookfeel.meterStickyClip", Type::Bool, tc, "Sticky clip indicators",
                     "A clip light stays on until clicked (R-10).", true));
    r.push_back(ranged("lookfeel.meterFloorDb", Type::Int, tc, "Meter floor",
                       "The lowest level a meter shows, in dB (R-10).", -70, -144, -20));
    r.push_back(make("lookfeel.hiDpi", Type::Bool, tc, "HiDPI",
                     "Draw at the display's full resolution (REAPER's HiDPI mode).", true));
    r.push_back(choice("lookfeel.dialogPosition", tc, "Dialog position",
                       "Where dialogs open: centred on the window, or at the mouse.", {"center", "mouse"}, "center"));

    // --- Audio (catalogue II §3) ----------------------------------------------------------------
    r.push_back(make("audio.inputDevice", Type::Text, "Audio", "Audio Input Device",
                     "The input device. Empty: use the system device.", ""));
    r.push_back(make("audio.outputDevice", Type::Text, "Audio", "Audio Output Device",
                     "The output device. Empty: use the system device.", ""));
    {
        // Live's Input Config and Output Config (manual 17.2), one record per audio device
        // under the device's name, kept with the application as Live keeps them (N20).
        Setting s = make("audio.channelConfig", Type::Record, "Audio", "Channel Configuration",
                         "Live's Input Config and Output Config (manual 17.2): for each audio "
                         "device, the mono channels and stereo pairs in use and their names, under "
                         "the device's name. A device with no record uses Live's default: its "
                         "channels 1, 2 and 1/2 on. Set from the Audio page's two dialogs.",
                         Value::object());
        s.check = checkChannelConfigs;
        r.push_back(std::move(s));
    }
    r.push_back(device("audio.outputRoles", Type::Text, "Audio", "Output roles",
                       "Each output pair's role: speakers, headphones or output (Bitwig). The cue "
                       "bus plays to the headphones (R-11). Stored with the device.",
                       ""));
    r.push_back(choice("audio.sampleRate", "Audio", "In/Out Sample Rate",
                       "The rate the device is opened at: 44.1 to 768 kHz, nothing lower "
                       "(ADR-0157). Default 44.1 kHz (ADR-0203). A project at another rate "
                       "raises the mismatch bar.",
                       sampleRateLadder(), 44100));
    r.push_back(choice("audio.srcQuality", "Audio", "Default SR & Pitch Conversion",
                       "Default quality of sample-rate and pitch conversion, as Live.", {"normal", "high"}, "high"));
    r.push_back(ranged("audio.driverErrorCompensationMs", Type::Real, "Audio", "Driver Error Compensation",
                       "Signed milliseconds added to the driver's correction for linear audio takes when Monitor "
                       "is Off or Keep Monitoring Latency is disabled.",
                       0.0, -150, 150));
    r.push_back(make("audio.testTone", Type::Bool, "Audio", "Test Tone", "Play a sine tone to the output.", false));
    r.push_back(ranged("audio.testToneVolumeDb", Type::Real, "Audio", "Tone Volume",
                       "The test tone's level, in dB.", -36.0, -70, 0));
    r.push_back(ranged("audio.testToneFrequencyHz", Type::Int, "Audio", "Tone Frequency",
                       "The test tone's frequency, in Hz.", 440, 20, 20000));
    r.push_back(ranged("audio.cpuSimulatorPercent", Type::Int, "Audio", "CPU Usage Simulator",
                       "A synthetic load, the benchmark's (BENCHMARKS.md), to test how far the "
                       "buffer holds.",
                       0, 0, 100));
    r.push_back(make("audio.loopbackSource", Type::Text, "Audio", "Loopback input",
                     "The master or a bus offered as a recordable input (ADR-0106). Empty: none.", ""));
    r.push_back(choice("audio.releaseDeviceInBackground", "Audio", "Release the device in the background",
                       "Close the audio device when ADI is in the background. Exclusive-mode "
                       "drivers need this (REAPER).",
                       {"never", "whenStopped", "always"}, "never"));
    r.push_back(make("audio.fallbackToSystemDevice", Type::Bool, "Audio", "Fall back to the system device",
                     "When a device cannot be opened, open the system device silently. ADI "
                     "always warns; this decides whether it also falls back.",
                     false));
    r.push_back(make("audio.recordPdcThresholdEnabled", Type::Bool, "Audio", "Bypass slow plug-ins when recording",
                     "Off, as Live: nothing is bypassed while recording. On: plug-ins with more "
                     "latency than the threshold are bypassed on armed tracks (R-12, ADR-0203).",
                     false));
    r.push_back(ranged("audio.recordPdcThresholdMs", Type::Real, "Audio", "Delay compensation threshold when recording",
                       "With the switch above on, plug-ins with more latency than this are "
                       "bypassed on armed tracks while recording; the mix is otherwise fully "
                       "compensated (R-12).",
                       10.0, 0, 500));
    r.push_back(make("audio.autoMute", Type::Bool, "Audio", "Automatic mute at a limit",
                     "Mute the output when it passes the limit: the one setting between a "
                     "feedback patch and a hearing test (REAPER). Off by default.",
                     false));
    r.push_back(ranged("audio.autoMuteLimitDb", Type::Real, "Audio", "Automatic mute limit",
                       "The level, in dBFS, above which the output mutes.", 12.0, 0, 24));
    r.push_back(make("audio.metronomeOutput", Type::Text, "Audio", "Metronome output",
                     "The output the metronome plays to. Empty: Live's Cue Out (ADR-0203).", ""));

    // --- File & Folder (catalogue II §6) ----------------------------------------------------------
    const std::string ff = "File & Folder";
    r.push_back(make("files.sampleEditor", Type::Path, ff, "Sample Editor",
                     "The external editor Edit opens a sample in.", ""));
    r.push_back(choice("files.sampleEditorOpens", ff, "Sample editor opens",
                       "Open the file in place, or open a separate copy.", {"copy", "inPlace"}, "inPlace"));
    r.push_back(ranged("cache.maxSizeMb", Type::Int, ff, "Maximum Cache Size",
                       "Decoding cache: decoded audio, analysis and peaks. The least recently "
                       "used goes first, never a file in use (ADR-0156). In MB; default 20 GB "
                       "(ADR-0203).",
                       20480, 0, 16777216));
    r.push_back(ranged("cache.minFreeSpaceMb", Type::Int, ff, "Minimum Free Space",
                       "Decoding cache: the free space kept on its disk; files are evicted to "
                       "keep it (ADR-0156). In MB.",
                       2048, 0, 16777216));
    r.push_back(make("cache.folder", Type::Path, ff, "Cache Folder",
                     "Where the decoding cache lives. Empty: the application cache folder (ADR-0149).", ""));
    r.push_back(make("files.projectsFolder", Type::Path, ff, "Default projects folder",
                     "Where new projects are saved. Empty: the ADI/Projects folder in your Documents.", ""));
    r.push_back(make("files.renderFolder", Type::Path, ff, "Default render folder",
                     "Where exports are written.", ""));
    r.push_back(make("files.recordFolder", Type::Path, ff, "Default record folder",
                     "Folder for in-progress audio and takes kept for recovery. Leave it empty to record "
                     "in the song folder. Finished takes go into the song's Samples/Recorded folder.",
                     ""));
    r.push_back(choice("files.copyImportedMedia", ff, "Copy imported media into the project",
                       "Always copies samples into the song. Ask lets you choose on each Arrangement drop. "
                       "Choose Never to use large libraries in place. Keep those files available.",
                       {"always", "ask", "never"}, "always"));
    r.push_back(choice("files.openOnStart", ff, "Open on start",
                       "What opens when ADI starts: nothing, the last project, or a template.",
                       {"nothing", "lastProject", "template"}, "template"));
    r.push_back(make("files.startTemplate", Type::Path, ff, "Start-up template",
                     "The project a new project starts from. Empty: the built-in one.", ""));
    r.push_back(make("files.defaultAuthor", Type::Text, ff, "Default author",
                     "The author new projects are given (Cubase).", ""));

    // --- Export (A7-03 c, ADR-0203): the export dialog's defaults, App scope. The
    // destination is files.renderFolder above; freeze renders are on Devices.
    const std::string ex = "Export";
    r.push_back(choice("export.fileType", ex, "File type",
                       "The format the export dialog starts with (A7-03 c). WAV, as Live.",
                       {"wav", "aiff", "flac", "mp3", "aac"}, "wav"));
    r.push_back(choice("export.bitDepth", ex, "Bit depth",
                       "The PCM depth the export dialog starts with: 16, 24 or 32, Live's three "
                       "(A7-03 c).",
                       {16, 24, 32}, 24));
    r.push_back(choice("export.dither", ex, "Dither",
                       "The dither the export dialog starts with when the depth is below 32-bit. "
                       "New exports start with triangular dither.",
                       {"none", "triangular", "rectangular", "pow-r1", "pow-r2", "pow-r3"}, "triangular"));
    r.push_back(make("export.nameTemplate", Type::Text, ex, "File name template",
                     "How exported files are named; {project} and {track} are filled in.",
                     "{project} - {track}"));
    r.push_back(choice("export.normalize", ex, "Normalize",
                       "Off, as Live's export dialog. Peak: Live's Normalize. Loudness: to the "
                       "LUFS target below (D-04 a).",
                       {"off", "peak", "loudness"}, "off"));
    r.push_back(ranged("export.loudnessTargetLufs", Type::Real, ex, "Loudness target",
                       "The integrated loudness a Loudness normalize aims for, in LUFS (D-04 a).",
                       -14.0, -36, 0));
    r.push_back(ranged("export.truePeakCeilingDb", Type::Real, ex, "True-peak ceiling",
                       "The true-peak level a Loudness normalize never passes, in dBTP (D-04 a).",
                       -1.0, -12, 0));

    // --- Library (catalogue II §7) ---------------------------------------------------------------
    r.push_back(choice("library.collectOnExport", "Library", "Collect Files on Export",
                       "Same three, same wording as Live.", {"always", "ask", "never"}, "ask"));
    r.push_back(make("library.backgroundIndexing", Type::Bool, "Library", "Index content folders in the background",
                     "Keep the browser's index current while ADI runs.", true));
    r.push_back(ranged("library.maxResults", Type::Int, "Library", "Maximum browser results",
                       "The most results a browser search shows. 0: unlimited (the default, so "
                       "nothing Live would show is hidden; ADR-0203).",
                       0, 0, 1000000));
    r.push_back(make("browser.lastLabel", Type::Text, "", "Last Browser label",
                     "The Browser label to restore when a project opens.", ""));
    {
        auto marks = make(kBrowserFavoriteMarksKey, Type::Record, "", "Browser Favorites",
                          "The Browser's favorite and collection color marks.", Value::object());
        marks.check = [](const Value &value, std::string &why) {
            for (const auto &[identity, mark] : value.items()) {
                if (identity.empty() || !mark.is_number_integer() || mark < 1 || mark > 255) {
                    why = "Browser Favorites needs an identity and at least one valid mark per item.";
                    return false;
                }
            }
            return true;
        };
        r.push_back(std::move(marks));
    }
    {
        auto labels = make(kBrowserLabelsKey, Type::Record, "", "Browser labels",
                           "Names and visibility of the Browser's sidebar labels.", Value::object());
        labels.check = [](const Value &value, std::string &why) {
            for (const auto &[key, label] : value.items()) {
                if (!key.starts_with("label:") || !label.contains("name") || !label["name"].is_string() ||
                    !label.contains("hidden") || !label["hidden"].is_boolean()) {
                    why = "Each Browser label needs a name and a visibility setting.";
                    return false;
                }
            }
            return true;
        };
        r.push_back(std::move(labels));
    }
    r.push_back(ranged(kBrowserSidebarWidthKey, Type::Int, "", "Browser sidebar width",
                       "The width of the Browser's left list, set by dragging the line beside it.",
                       kBrowserSidebarWidthDefault, kBrowserSidebarWidthMin, kBrowserSidebarWidthMax));
    r.push_back(make(kBrowserColumnsKey, Type::Text, "", "Browser columns",
                     "The columns the Browser's list shows beside Name, chosen from its header's menu.", ""));
    r.push_back(make(kBrowserShowExtensionsKey, Type::Bool, "", "Browser file extensions",
                     "Show file names in the Browser with their extension.", true));
    // Options > Accessibility (manual 40.1.3). Like Browser Preview, these
    // are application preferences with their own menu, outside the song.
    r.push_back(make("accessibility.infoText", Type::Bool, "", "Speak Info Text",
                     "Announce the Info View text of the current control.", false));
    r.push_back(make("accessibility.menuCommands", Type::Bool, "", "Speak Menu Commands",
                     "Announce menu commands when invoked.", true));
    r.push_back(make("accessibility.sliderLimits", Type::Bool, "", "Speak Minimum and Maximum Sliders Values",
                     "Read the limits when a slider receives focus.", false));
    r.push_back(make("accessibility.seconds", Type::Bool, "", "Speak Time in Seconds",
                     "Announce positions in seconds instead of bars and beats.", false));
    r.push_back(make("accessibility.parameterStates", Type::Bool, "", "Speak Parameter States",
                     "Read the current value and automation state when a slider receives focus.", false));
    r.push_back(make("accessibility.extendedMidiNotes", Type::Bool, "", "Speak Extended MIDI Note Description",
                     "Include note timing and velocity when navigating MIDI notes.", true));
    r.push_back(make(kBrowserPreviewEnabledKey, Type::Bool, "", "Browser Preview",
                     "Play an audio file when it is selected in the Browser.", kBrowserPreviewStartsEnabled));
    r.push_back(ranged(kStandalonePreviewLevelKey, Type::Real, "", "Preview level without a song",
                       "The level of sample previews on outputs 1 and 2 when no song is open.",
                       kStandalonePreviewLevelDb, -70.0, 0.0));
    r.push_back(make(kAutomationArmedKey, Type::Bool, "", "Automation Arm",
                     "Whether moving a control during Arrangement Record writes automation. "
                     "Kept with the application, not the song (SC-548).",
                     true));

    // --- Plug-Ins (catalogue II §8) --------------------------------------------------------------
    r.push_back(make("plugins.useVst3SystemFolders", Type::Bool, "Plug-Ins", "Use VST3 Plug-In System Folders",
                     "Scan the format's default locations, as well as the custom folders.", true));
    r.push_back(make("plugins.autoOpenWindows", Type::Bool, "Plug-Ins", "Auto-Open Plug-In Windows",
                     "Open a plug-in's window when it is added.", true));
    r.push_back(make("plugins.multipleWindows", Type::Bool, "Plug-Ins", "Multiple Plug-In Windows",
                     "Allow more than one plug-in window open at once.", false));
    r.push_back(make("plugins.autoHideWindows", Type::Bool, "Plug-Ins", "Auto-Hide Plug-In Windows",
                     "Show only the selected track's plug-in windows.", true));
    r.push_back(make("plugins.editorsAlwaysOnTop", Type::Bool, "Plug-Ins", "Plug-in windows always on top",
                     "Third-party plug-in windows float above ADI (ADR-0076).", true));
    r.push_back(device("plugins.windowScale", Type::Choice, "Plug-Ins", "Plug-in window scaling",
                       "An override for the one plug-in that draws wrong on HiDPI: 100, 150 or "
                       "200 %. Stored with the device.",
                       "auto", {"auto", 100, 150, 200}));
    r.push_back(device("plugins.ignoreBroadcasts", Type::Bool, "Plug-Ins", "Ignore parameter broadcasts",
                       "For the plug-in that floods: its unsolicited parameter changes are "
                       "dropped instead of becoming ops (ADR-0110). Stored with the device.",
                       false));

    // --- Record, Warp & Launch (catalogue II §9) ----------------------------------------------------
    r.push_back(choice("record.bitDepth", "Record, Warp & Launch", "WAV / RF64 bit depth",
                       "New recordings use WAV and promote automatically to RF64 at 4 GiB. Choose 16-bit PCM, "
                       "24-bit PCM or 32-bit float. A change applies to the next take.",
                       {16, 24, 32}, 32));
    r.push_back(make("record.writeBext", Type::Bool, "Record, Warp & Launch", "Broadcast Wave (bext)",
                     "Write timecode, description and originator into recordings (ADR-0132 d2).", false));
    r.push_back(make("record.writeIxml", Type::Bool, "Record, Warp & Launch", "iXML", "Write an iXML chunk into recordings.", false));
    r.push_back(make("record.exclusiveArm", Type::Bool, "Record, Warp & Launch", "Exclusive Arm",
                     "Arming a track disarms the others.", true));
    r.push_back(make("record.exclusiveSolo", Type::Bool, "Record, Warp & Launch", "Exclusive Solo",
                     "Soloing a track unsolos the others.", true));
    r.push_back(choice("record.clipUpdateRate", "Record, Warp & Launch", "Clip Update Rate",
                       "How often changes to a playing clip take effect.",
                       {"none", "1/32", "1/16", "1/8", "1/4", "1/2", "1 bar"}, "1/16"));
    r.push_back(make("record.startPlaybackWithRecord", Type::Bool, "Record, Warp & Launch", "Start Playback with Record",
                     "Pressing Record also starts playback.", true));
    r.push_back(make("record.startPlaybackWithTapTempo", Type::Bool, "Record, Warp & Launch", "Start Playback with Tap Tempo",
                     "Tapping one bar of beats starts playback on the next beat.", false));
    r.push_back(choice("record.shortSampleMode", "Record, Warp & Launch", "Loop/Warp Short Samples",
                       "Live's four choices for a short sample: Unwarped One Shot, Warped One Shot, "
                       "Warped Loop, or Auto (Live's classifier). Nothing runs on drop: every drop "
                       "arrives clean, whatever its length (ADR-0203 d12; ADR-0214 d1). The choice "
                       "governs what Warp, pressed on the clip, and the import prompt's Warp choice "
                       "do (ADR-0214 d2, d3); the short/long threshold is provisional at 60 s until "
                       "it is read on Live 12.4.",
                       {"unwarpedOneShot", "warpedOneShot", "warpedLoop", "auto"}, "auto"));
    r.push_back(choice("record.defaultWarpMode", "Record, Warp & Launch", "Default Warp Mode",
                       "The warp mode new clips get. ADI's stretch is its own (ADR-0061); the "
                       "names follow Live.",
                       {"beats", "tones", "texture", "re-pitch", "complex", "complexPro"}, "beats"));
    r.push_back(make("record.warpDetectTempoChanges", Type::Bool, "Record, Warp & Launch", "Warp: detect tempo changes",
                     "On: Live's Auto-Warp places a marker on the first beat of each bar (Live "
                     "12 manual 9.2.3). Off: Warp From Here (Straight) (ADR-0132 d7, ADR-0203).",
                     true));
    r.push_back(choice("record.warpInsertFrom", "Record, Warp & Launch", "Warp: insert from",
                       "When Warp runs, 1.1.1 goes on the first beat or at the sample start (ADR-0132 d7).",
                       {"firstBeat", "sampleStart"}, "firstBeat"));
    r.push_back(choice("record.autoArmOnSelect", "Record, Warp & Launch", "Auto-arm on select",
                       "Choose which tracks arm when selected. The default keeps arming manual.",
                       {"none", "instrumentAndMidi", "all"}, "none"));
    r.push_back(make("record.discardIncompleteTakes", Type::Bool, "Record, Warp & Launch", "Discard incomplete takes",
                     "In loop recording, drop a first or last take shorter than the threshold "
                     "(REAPER). Off, as Live keeps every loop-recording pass (ADR-0203).",
                     false));
    r.push_back(ranged("record.completeTakePercent", Type::Int, "Record, Warp & Launch", "Complete take threshold",
                       "The share of the loop a take must cover to be kept, in percent.", 50, 0, 100));
    r.push_back(make("record.snapMidiPartsToBars", Type::Bool, "Record, Warp & Launch", "Snap MIDI clips to bars",
                     "A recorded MIDI clip starts and ends on bars, as Live's do (Cubase).", true));

    // --- Tempo & MIDI (catalogue II §5) ------------------------------------------------------------------
    r.push_back(make("midi.controlSurfaceScripts", Type::PathList, "Tempo & MIDI", "Controller script folders",
                     "Folders of controller extensions, Bitwig's model (R-14).", Value::array()));
    r.push_back(choice("midi.takeoverMode", "Tempo & MIDI", "Takeover Mode",
                       "How a controller takes over a value it does not match; overridable per controller.",
                       {"none", "pickup", "valueScaling"}, "pickup"));
    r.push_back(make("midi.focusDialPort", Type::Text, "Tempo & MIDI", "Master focus dial: port",
                     "The port of the one encoder that controls whatever is under the mouse, or "
                     "the last touched plug-in parameter (ADR-0130). Empty: not bound.",
                     ""));
    r.push_back(ranged("midi.focusDialChannel", Type::Int, "Tempo & MIDI", "Master focus dial: channel",
                       "The encoder's MIDI channel (ADR-0130).", 1, 1, 16));
    r.push_back(ranged("midi.focusDialCc", Type::Int, "Tempo & MIDI", "Master focus dial: CC",
                       "The encoder's controller number (ADR-0130).", 0, 0, 127));
    r.push_back(choice("midi.focusDialMode", "Tempo & MIDI", "Master focus dial: encoder mode",
                       "How the encoder encodes a turn (ADR-0130).",
                       {"absolute", "relativeTwosComplement", "relativeBinaryOffset", "relativeSignBit"},
                       "relativeTwosComplement"));
    r.push_back(device("midi.port.name", Type::Text, "Tempo & MIDI", "Last known port name",
                       "Stored with this MIDI port so its settings can be found if the identifier changes.", ""));
    r.push_back(device("midi.port.track", Type::Bool, "Tempo & MIDI", "Track",
                       "The port sends or receives track MIDI. Stored per port.", false));
    r.push_back(make(kNewMidiInputTrackKey, Type::Bool, "Tempo & MIDI", "Track on for new MIDI inputs",
                     "Set the initial Track switch when a new MIDI input is discovered.",
                     kDefaultTrackOnForNewMidiInputs));
    r.push_back(device("midi.port.sync", Type::Bool, "Tempo & MIDI", "Sync", "The port sends or takes sync. Stored per port.", false));
    r.push_back(device("midi.port.remote", Type::Bool, "Tempo & MIDI", "Remote",
                       "The port may be MIDI-mapped. Stored per port.", false));
    r.push_back(device("midi.port.mpe", Type::Bool, "Tempo & MIDI", "MPE",
                       "The port carries MPE. The route per plug-in is ADR-0134 d7's. Stored per port.", false));
    r.push_back(device("midi.port.clockSyncDelayMs", Type::Real, "Tempo & MIDI", "MIDI Clock Sync Delay",
                       "Milliseconds of clock offset, in and out (Bitwig). Stored per port.", 0.0));
    r.back().min = -300.0;
    r.back().max = 300.0;
    r.push_back(device("midi.port.syncType", Type::Choice, "Tempo & MIDI", "Sync Type",
                       "MIDI clock or MIDI timecode. Stored per port.", "clock", {"clock", "mtc"}));
    r.push_back(device("midi.port.mtcFrameRate", Type::Choice, "Tempo & MIDI", "MTC Frame Rate",
                       "Stored per port.", "25", {"24", "25", "29.97df", "30"}));
    r.push_back(device("midi.port.mtcStartOffset", Type::Text, "Tempo & MIDI", "MTC Start Offset",
                       "Timecode at the song start, hh:mm:ss:ff. Stored per port.", "00:00:00:00"));
    {
        // SRF-05 (`docs/PLAN.md`; R-e): the per-port rows above had no home, Device scope being
        // what AppSettings::write refuses. Their home is one App record, a port's fields under
        // its identifier (healed by name when the identifier changes), kept with the application
        // as audio.channelConfig keeps Live's channel configuration (N20).
        Setting s = make("midi.ports", Type::Record, "Tempo & MIDI", "MIDI Ports",
                         "Live's MIDI Ports table: for each port, under its identifier, the last known name, Track, Sync, "
                         "Remote and MPE, the MIDI Clock Sync Delay, the Sync Type and the MTC frame "
                         "rate and start offset, each a midi.port.* row. A port with no record uses "
                         "their defaults (the plan's SRF-05).",
                         Value::object());
        s.check = checkMidiPorts;
        r.push_back(std::move(s));
    }
    r.push_back(make("midi.resetOnStop", Type::Bool, "Tempo & MIDI", "Reset on stop",
                     "Send reset events when the transport stops (Cubase).", true));
    r.push_back(make("midi.insertResetAfterRecord", Type::Bool, "Tempo & MIDI", "Insert reset events after record",
                     "End a recording with reset events, so a held pedal does not stick (Cubase).", true));
    r.push_back(make("midi.recordFilter", Type::Text, "Tempo & MIDI", "MIDI filter: record",
                     "Message types and channels never recorded, comma-separated (Cubase).", ""));
    r.push_back(make("midi.thruFilter", Type::Text, "Tempo & MIDI", "MIDI filter: thru",
                     "Message types and channels never echoed, comma-separated (Cubase).", ""));
    r.push_back(make("midi.extendEarlyNotes", Type::Bool, "Tempo & MIDI", "Play notes that start before the clip",
                     "A note a few ticks before a clip starts still sounds (Cubase).", true));
    r.push_back(make("midi.envelopeAutoReset", Type::Bool, "Tempo & MIDI", "MIDI Envelope Auto-Reset",
                     "Resets certain MIDI control messages at the start of a new clip, as Live's "
                     "Options entry (Live 12 manual 26.1; ADR-0203).",
                     true));

    // --- Editing (catalogue III: Cubase and REAPER) ---------------------------------------------
    r.push_back(make("editing.autoSelectUnderCursor", Type::Bool, "Editing", "Select clips under the cursor",
                     "Clips under the edit cursor are selected (Cubase, R-21).", false));
    r.push_back(make("editing.deleteOverlaps", Type::Bool, "Editing", "Delete overlaps",
                     "A clip moved onto another replaces the overlapped part, as in Live (R-21).", true));
    r.push_back(make("editing.clipsGetTrackNames", Type::Bool, "Editing", "Clips get track names",
                     "A clip moved to another track takes its name (Cubase, R-21).", false));
    r.push_back(make("editing.trackFollowsClipSelection", Type::Bool, "Editing", "Track selection follows clips",
                     "Selecting a clip selects its track (R-21).", true));
    r.push_back(make("editing.automationFollowsClips", Type::Bool, "Editing", "Automation follows clips",
                     "Moving a clip moves the automation under it. On by default (R-21).", true));
    r.push_back(ranged("editing.dragDelayMs", Type::Int, "Editing", "Drag delay",
                       "Milliseconds before a click becomes a drag, so a click never moves a clip.", 150, 0, 1000));
    r.push_back(make("editing.wheelForVolumeAndFades", Type::Bool, "Editing", "Mouse wheel for clip volume and fades",
                     "The wheel over a clip's handle changes its volume or fade (ADR-0115).", true));
    r.push_back(make("editing.mutedClipsAsDeleted", Type::Bool, "Editing", "Treat muted clips as deleted",
                     "Muted clips are ignored by edits and overlaps (Cubase).", false));
    r.push_back(choice("editing.importOptions", "Editing", "Audio import options",
                       "Show the import options, or use the last ones.", {"ask", "always", "never"}, "ask"));
    r.push_back(choice("editing.bounceReplaces", "Editing", "On bounce",
                       "A bounce replaces the clips it was made from, keeps them, or asks.",
                       {"ask", "replace", "keep"}, "ask"));
    r.push_back(make("editing.zoomInRuler", Type::Bool, "Editing", "Zoom while locating in the ruler",
                     "Dragging vertically in the ruler zooms, as in Live.", true));
    r.push_back(choice("editing.editorOpensIn", "Editing", "Editor opens in",
                       "A double-click opens the editor in the lower zone or a window (ADR-0063).",
                       {"lowerZone", "window"}, "lowerZone"));
    r.push_back(make("editing.editorFollowsSelection", Type::Bool, "Editing", "Editor follows selection",
                     "The editor shows the selected clip.", true));
    r.push_back(make("editing.cursorFollowsSelection", Type::Bool, "Editing", "Edit cursor follows selection",
                     "Selecting moves the edit cursor to the selection (REAPER).", true));
    r.push_back(make("editing.linkLoopToSelection", Type::Bool, "Editing", "Link loop to time selection",
                     "The loop follows the time selection (REAPER).", false));
    r.push_back(ranged("editing.transientSensitivity", Type::Int, "Editing", "Transient sensitivity",
                       "How readily transients are detected (REAPER).", 50, 0, 100));
    r.push_back(make("editing.rippleLockedClips", Type::Bool, "Editing", "Ripple moves locked clips",
                     "Ripple editing also moves locked clips (REAPER).", false));
    r.push_back(make("editing.splitAllWithNoSelection", Type::Bool, "Editing", "Split all at the cursor",
                     "With nothing selected, Split splits every track at the cursor (REAPER).", false));
    r.push_back(choice(kEmptyArrangementTrackKey, "Editing", "Double-click below tracks",
                       "Choose the track created by a double-click in the empty Arrangement. Ask remembers the answer.",
                       {"Ask", "MIDI Track", "Audio Track", "FX Channel"}, "Ask"));

    // --- Mixing (catalogue III). No default send level and no New track page: a
    // new send starts at -inf and a new track at Live's defaults (fader 0 dB, in
    // the mixer, envelopes hidden); Live's Save as Default Track is the way to
    // change them (ADR-0203).
    r.push_back(make("mixing.groupMuteMutesSources", Type::Bool, "Mixing", "Group mute mutes sources",
                     "Muting a group mutes the tracks that feed it (Cubase; ADR-0044).", true));
    r.push_back(make("mixing.soloInFront", Type::Bool, "Mixing", "Solo in front",
                     "Soloing leaves the rest of the mix audible, lowered (REAPER).", false));
    r.push_back(ranged("mixing.soloInFrontDb", Type::Real, "Mixing", "Solo in front level",
                       "How far the rest of the mix is lowered, in dB.", -18.0, -60, 0));
    r.push_back(make("mixing.soloBus", Type::Bool, "Mixing", "Solo through a dedicated bus",
                     "Soloed tracks play through a solo bus (REAPER).", false));

    // --- Transport (catalogue III). Effects always keep running when the transport
    // stops, so tails ring out, as Live; there is no run-for-N-ms setting (ADR-0203).
    r.push_back(ranged("transport.windSpeed", Type::Real, "Transport", "Wind speed",
                       "How fast fast-forward and rewind move, in bars per second (Cubase).", 4.0, 0.25, 64));
    r.push_back(make("transport.locateOnClick", Type::Bool, "Transport", "Locate on click in empty space",
                     "A click in empty track space moves the playhead, as in Live.", true));
    r.push_back(make("transport.loopSwitchTakesSelection", Type::Bool, "Transport", "Loop switch takes time selection",
                     "Click Loop to use the selected time. With no time selected, Loop toggles the current brace.", false));
    r.push_back(choice("transport.seekOnClick", "Transport", "Seek on click",
                       "Where a click moves the playhead during playback (REAPER).",
                       {"ruler", "rulerAndEmptyArea", "anywhere"}, "rulerAndEmptyArea"));
    r.push_back(make("transport.stopAtProjectEnd", Type::Bool, "Transport", "Stop at the end of the project",
                     "Playback stops after the last clip (REAPER).", false));
    r.push_back(make("transport.commitFieldsAfterPause", Type::Bool, "Transport", "Commit fields after a pause",
                     "A transport field commits one second after typing stops (REAPER).", true));

    // --- Link (catalogue II §4) and Sync (IV §2): Live's Link tab holds Show Link Toggle, Start
    // Stop Sync, PTP and the LAN audio node (ADR-0203 d11); the rest of sync is ADI's Sync page ---------------------------------------------------------
    r.push_back(make("sync.linkEnabled", Type::Bool, "Sync", "Link", "Join an Ableton Link session.", false));
    r.push_back(make("sync.showLinkToggle", Type::Bool, "Link", "Show Link Toggle",
                     "Show the Link switch in the control bar, as Live does (ADR-0203 d11).", true));
    r.push_back(make("sync.linkStartStopSync", Type::Bool, "Link", "Start Stop Sync",
                     "Share start and stop with Link peers.", false));
    // No "sync in" chooser and no incoming-tempo responsiveness slider: Live lets Link and MIDI
    // sync run together, so Bitwig's chooser goes (ADR-0203 d9; the plan's TM-LS-03 and R-e). MIDI
    // sync is the per-port midi.port.* rows, their home midi.ports.
    r.push_back(ranged("sync.lanJitterBufferMs", Type::Int, "Link", "LAN audio: jitter buffer",
                       "Default for new LAN audio nodes (ADR-0126); each node keeps its own.", 40, 5, 500));
    r.push_back(choice("sync.lanCodec", "Link", "LAN audio: codec", "Default for new LAN audio nodes (ADR-0126).",
                       {"pcm", "opus"}, "opus"));
    r.push_back(ranged("sync.lanBitrateKbps", Type::Int, "Link", "LAN audio: bitrate",
                       "Default for new LAN audio nodes, in kbit/s (ADR-0126).", 256, 32, 1536));
    r.push_back(make("sync.ptpEnabled", Type::Bool, "Link", "PTP",
                     "PTP as a shared timebase and a measurement across AudioGridder servers (ADR-0107).", false));
    r.push_back(ranged("sync.ptpDomain", Type::Int, "Link", "PTP domain", "The PTP domain listened to.", 0, 0, 127));
    r.push_back(make("sync.ptpAdapters", Type::Text, "Link", "PTP network adapters",
                     "The adapters PTP runs on, comma-separated. Empty: none.", ""));
    r.push_back(make("sync.ptpGrandmasters", Type::Text, "Link", "PTP grandmasters",
                     "The grandmasters allowed, by IP and MAC address, comma-separated. "
                     "Announcements from anything else are ignored (ADR-0145 d7).",
                     ""));
    r.push_back(make("sync.audioGridderDiscovery", Type::Bool, "Plug-Ins", "Find AudioGridder servers",
                     "Find remote plug-in servers by mDNS/Bonjour (ADR-0053, ADR-0145 d6).", false));

    // --- Engine (catalogue IV §1) ------------------------------------------------------------------
    r.push_back(ranged("engine.compensationHeadroomSamples", Type::Int, "Engine", "Compensation headroom",
                       "The ring headroom the graph reserves, so a latency change is a tap move "
                       "and not a rebuild (ADR-0088). Advanced.",
                       8192, 512, 65536));

    // --- Licenses & Updates (catalogue II §10): Updates, then Privacy as its section ----------------------------------------------------------------
    r.push_back(make("updates.checkOnLaunch", Type::Bool, "Licenses & Updates", "Check for updates",
                     "Check on launch and show the release notes; the download is manual.", true));
    r.push_back(choice("updates.channel", "Licenses & Updates", "Release channel", "Stable, or beta releases too (Bitwig).",
                       {"stable", "beta"}, "stable"));
    r.push_back(make("privacy.diagnosticLog", Type::Bool, "Licenses & Updates", "Write a diagnostic log",
                     "Record the ADI version, project names and window messages in a local log for support. "
                     "Nothing is sent (R-20).", false));
    r.push_back(make("settings.logChanges", Type::Bool, "Licenses & Updates", "Log settings changes",
                     "Settings changes are logged, with the time and the old and new value "
                     "(A6-20, ADR-0203). Off: a person's changes are not logged; the agent's "
                     "always are (ADR-0125 d3).",
                     true));

    // --- AI agent (catalogue IV §3) ------------------------------------------------------------------
    r.push_back(ranged("agent.maxOpsPerMinute", Type::Int, "AI", "Rate cap",
                       "Ops per minute the agent may commit at Apply tier (AI-AGENT 6). Default "
                       "6000 (ADR-0203).",
                       6000, 1, 100000));
    r.push_back(make("agent.endpoint", Type::Text, "AI", "Model endpoint",
                     "Which model service, local RPC or remote. The key is kept in the OS "
                     "keychain, never here.",
                     ""));
    r.push_back(choice("agent.asyncServices", "AI", "Stem separation and other services",
                       "Stem separation runs built in, offline, in its own process (Live 12's "
                       "four stems); or a named service on this machine or network, or a cloud "
                       "API, for more stems or other models (ADR-0064 d4 amended by ADR-0203).",
                       {"builtin", "local", "remote"}, "builtin"));
    r.push_back(make("agent.resultsFolder", Type::Path, "AI", "Results folder",
                     "Where async AI jobs keep their results (ADR-0064). Empty: the cache.", ""));

    // --- Windows and views (catalogue IV §4) ---------------------------------------------------
    r.push_back(choice("windows.defaultView", "Windows", "Default view",
                       "The view a project opens in: Main, Macro or Micro (ADR-0112).",
                       {"main", "macro", "micro"}, "main"));
    r.push_back(make("windows.rememberFloatingPerDisplay", Type::Bool, "Windows", "Remember floating panels",
                     "Floating panels reopen where they were, per display (ADR-0063).", true));
    r.push_back(make("windows.snapshotName", Type::Text, "Windows", "Snapshot name",
                     "The default name File > Take Snapshot offers (ADR-0128).", "[Project] [YYYY-MM-DD HH:MM]"));
    {
        // WIN-02 (`docs/PLAN.md`; R-e): the one placement rule's record.
        Setting s = make("window.places", Type::Record, "Windows", "Window places",
                         "Where the main window and Settings reopen: one record per window holding "
                         "its display, the area shown, its rectangle and whether it was full screen; "
                         "saved on move and checked again when the displays change (the plan's "
                         "WIN-02; ADR-0063 d2; ADR-0180 d3, d7). Floating windows keep theirs in "
                         "the project's ui_view.",
                         Value::object());
        s.check = checkWindowPlaces;
        r.push_back(std::move(s));
    }
    r.push_back(make("devices.pdAnalyserOpen", Type::Bool, "Devices", "Pd analyser view open",
                     "A Pd device's analyser view opens with it (ADR-0116).", false));

    // --- Music (catalogue IV §5) ---------------------------------------------------------------
    r.push_back(make("music.defaultTuning", Type::Text, "Music", "Default tuning",
                     "The tuning new projects start with: 12-TET, or a maqam or other table (ADR-0103).",
                     "12-TET"));
    r.push_back(choice("music.pitchNaming", "Music", "Pitch naming",
                       "English, German (B as H: the German and Hebrew markets read H) or Solfège.",
                       {"english", "german", "solfege"}, "english"));
    r.push_back(choice("music.middleC", "Music", "Middle C",
                       "Which octave number middle C gets.", {"C3", "C4"}, "C3"));
    r.push_back(ranged("music.defaultTempo", Type::Real, "Music", "Default tempo",
                       "The tempo new projects start at, in BPM.", 120.0, 20, 999));
    {
        Setting ts = make("music.defaultTimeSignature", Type::Text, "Music", "Default time signature",
                          "The time signature new projects start in.", "4/4");
        ts.check = [](const Value& v, std::string& why) -> bool {
            const std::string& text = v.get_ref<const std::string&>();
            std::size_t i = 0;
            const auto skip = [&] {
                while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])))
                    ++i;
            };
            const auto num = [&]() -> int {
                const std::size_t start = i;
                int val = 0;
                while (i < text.size() && i - start < 3 && std::isdigit(static_cast<unsigned char>(text[i])))
                    val = val * 10 + (text[i++] - '0');
                return (i > start && i - start <= 2) ? val : -1;
            };
            skip();
            const int numerator = num();
            const std::size_t beforeDelim = i;
            skip();
            if (i < text.size() && (text[i] == '/' || text[i] == ',' || text[i] == '.')) {
                ++i;
                skip();
            } else if (i == beforeDelim) {
                why = "music.defaultTimeSignature must be N/D (numerator 1-99, denominator 1, 2, 4, 8 or 16)";
                return false;
            }
            const int denominator = num();
            skip();
            const bool validDen = denominator == 1 || denominator == 2 || denominator == 4 ||
                                  denominator == 8 || denominator == 16;
            if (numerator < 1 || numerator > 99 || !validDen || i != text.size()) {
                why = "music.defaultTimeSignature must be N/D (numerator 1-99, denominator 1, 2, 4, 8 or 16)";
                return false;
            }
            return true;
        };
        r.push_back(std::move(ts));
    }

    // --- Devices and DSP (catalogue IV §6). No externals path: the DAW uses embedded
    // libpd only, and nothing loads from disk (A6-31, ADR-0188 d8, ADR-0203).
    r.push_back(make("devices.pdPatchFolder", Type::Path, "Devices", "Pd patch folder",
                     "Where new Pd patches are saved (ADR-0145 d8).", ""));
    r.push_back(ranged("devices.freezeTailSeconds", Type::Real, "Devices", "Freeze tail",
                       "Seconds of tail a freeze renders after the last clip (ADR-0059).", 4.0, 0, 120));
    r.push_back(make("devices.freezeMutedClipsSilent", Type::Bool, "Devices", "Muted clips freeze silent",
                     "Muted clips render as silence in a freeze (ADR-0059, REAPER).", true));
    r.push_back(choice("shortcuts.preset", "Shortcuts", "Key map",
                       "Keys named after the three references, so a Cubase user has Cubase's keys "
                       "on day one (R-25).",
                       {"live", "cubase", "bitwig"}, "live"));
    r.push_back(make("shortcuts.computerMidiKeyboard", Type::Bool, "Shortcuts", "Computer MIDI keyboard",
                     "The computer keyboard plays notes (Bitwig, Live).", false));
    {
        // WIN-04 (`docs/PLAN.md`; R-e): the user's keys on top of the key map.
        Setting s = make("shortcuts.overrides", Type::Record, "Shortcuts", "Shortcut overrides",
                         "Your own keys on top of the key map: a command's stable id mapped to its "
                         "canonical chord texts, an empty list for none; re-applied after every "
                         "reload and compared before it is written, so a preset switch keeps them "
                         "(the plan's WIN-04; ADR-0180 d6).",
                         Value::object());
        s.check = checkShortcutOverrides;
        r.push_back(std::move(s));
    }

    // --- Control (catalogue IV §8): win's rows for the one control listener (ADR-0232 d1, d7;
    // the plan's CTL-05 and CTL-09). Off by default, loopback only; the page that shows the token,
    // the pairing code and the clients is the window's. Never the agent's.
    r.push_back(make("control.enabled", Type::Bool, "Control", "Control API",
                     "Start the one control listener: JSON-RPC 2.0 over one loopback WebSocket, "
                     "shared by agents, surfaces, scripts and the test surface (ADR-0232 d1). Off "
                     "by default; nothing past loopback (ADR-0039 d4).",
                     false));
    r.push_back(ranged("control.port", Type::Int, "Control", "Port",
                       "The listener's port on 127.0.0.1; 0 means any free port (ADR-0232 d1).",
                       0, 0, 65535));
    r.push_back(make("control.allowedOrigins", Type::Text, "Control", "Allowed origins",
                     "Browser origins the listener accepts, comma-separated; a request whose Origin "
                     "is not listed is refused (the plan's CTL-05). Empty: none.",
                     ""));
    r.push_back(choice("control.tokenLocation", "Control", "Session token location",
                       "Copy the session token from ADI, or discover it from an owner-only local file.",
                       {"show", "file"}, "show"));
}

std::vector<Setting> build() {
    std::vector<Setting> r;
    // --- Display & Input and Theme & Colors: the agent's whitelist lives mostly here (ADR-0125 d2) --
    r.push_back(choice("lookfeel.theme", "Theme & Colors", "Theme",
                       "Colour theme of the application. Dark is the default.",
                       {"dark", "midgrey", "light", "mixview", "os"}, "dark", true));
    r.push_back(choice("lookfeel.density", "Theme & Colors", "Density",
                       "Compact fits more controls on screen. Open increases control size and spacing.",
                       {"compact", "open"}, "compact"));
    r.push_back(choice("lookfeel.language", "Display & Input", "Language",
                       "Interface language. Hebrew runs right to left in text containers only "
                       "(ADR-0125 d4).",
                       {"en", "he"}, "en"));
    r.push_back(make("lookfeel.zoomOnSelection", Type::Bool, "Display & Input", "Zoom on Selection",
                     "On, as Live: Ctrl/Cmd + wheel zooms around the current selection (Live 12 "
                     "manual 6.2). Off: it zooms around the cursor (ADR-0145 d2 as amended by "
                     "ADR-0203).",
                     true, true));
    r.push_back(ranged("window.zoom", Type::Table, "Display & Input", "Zoom Display",
                       "Live's Zoom Display, kept per window and per display (ADR-0129 d3; ADR-0203 "
                       "d11): each window zooms itself with Ctrl/Cmd + and -, and this table is "
                       "where the result lives, 1 = 100 %, from 50 % to 500 % in 1 % steps. A row is "
                       "\"<window>@<display>\", the display named by its geometry and DPI as the "
                       "floating windows name theirs (N4).",
                       Value::object(), 0.5, 5.0));
    r.push_back(choice("lookfeel.knobMode", "Display & Input", "Knob drag mode",
                       "How a knob follows the mouse. Vertical is Live's (R-09).",
                       {"vertical", "horizontal", "rotary"}, "vertical", true));
    r.push_back(ranged("lookfeel.tooltipDelayMs", Type::Int, "Display & Input", "Tooltip delay",
                       "Milliseconds before a floating tooltip appears, 500 to 800 "
                       "(ADR-0131 d1).",
                       600, 500, 800, true));
    r.push_back(make("lookfeel.followPlayhead", Type::Bool, "Display & Input", "Follow playhead",
                     "Scroll the arrangement to keep the playhead in view.", true, true));
    r.push_back(make("lookfeel.showInfoView", Type::Bool, "Display & Input", "Info View",
                     "Show the docked Info View, which describes what the mouse is over "
                     "(ADR-0131 d1).",
                     true, true));
    r.push_back(make("lookfeel.showMeterPeakHold", Type::Bool, "Theme & Colors", "Meter peak hold",
                     "Hold the highest meter level for a moment (R-10).", true, true));

    // --- Audio: never the agent's (ADR-0125 d2) -----------------------------
    r.push_back(choice("audio.driverType", "Audio", "Driver Type",
                       "The audio driver. ASIO is opened only through JUCE's wrapper; there is "
                       "no raw bypass (ADR-0145 d5). Empty means the system default.",
                       {"", "ASIO", "WASAPI", "WASAPI Exclusive", "WASAPI Low Latency", "DirectSound",
                        "CoreAudio", "ALSA", "PipeWire/JACK"},
                       ""));
    r.push_back(choice("audio.bufferSize", "Audio", "Buffer Size",
                       "Samples per block, chosen by hand: 64 to 4096. There is no 32 and no "
                       "automatic switching; a driver that grants less still runs and is shown "
                       "as granted (ADR-0145 d5). Default 512 (ADR-0203).",
                       {64, 128, 256, 512, 1024, 2048, 4096}, 512));
    r.push_back(make("audio.warnOnCurrentCpuOverload", Type::Bool, "", "Warn on Current CPU Overload",
                     "Show the CPU meter's warning while audio processing exceeds the buffer deadline.", false));
    r.push_back(choice(kGraphWorkersKey, "", "Graph workers",
                       "Auto enables workers for device buffers of 1024 samples or more. "
                       "Off keeps graph processing serial (ADR-0248 d6).",
                       {"auto", "off"}, "auto"));
    r.push_back(choice("audio.processingPrecision", "Audio", "Processing precision",
                       "32: the engine processes in 32-bit float and sums every mix point in "
                       "64-bit, as Live does (the default). 64: the whole engine in 64-bit float, "
                       "as Cubase's Processing Precision; a plug-in that cannot take 64-bit is "
                       "processed at 32. 64 costs about twice the engine's buffer memory and "
                       "more CPU (ADR-0207 d2).",
                       {32, 64}, 32));
    r.push_back(make("audio.silentResampling", Type::Bool, "Audio", "Resample silently",
                     "When the project and the hardware disagree on sample rate, resample "
                     "without showing the mismatch bar (ADR-0145 d3).",
                     false));
    r.push_back(make("audio.keepMonitoringLatency", Type::Bool, "Record, Warp & Launch",
                     "Keep Monitoring Latency in Recorded Audio",
                     "Record what you heard, latency included, as Live does (ADR-0132 d10).",
                     true));
    r.push_back(make("audio.reducedLatencyWhenMonitoring", Type::Bool, "Audio",
                     "Reduced latency when monitoring",
                     "Input-monitored tracks skip delay compensation, so they have the lowest "
                     "latency and may be out of sync with compensated tracks (Live 12 manual, "
                     "Options menu; ADR-0203). Nothing is bypassed.",
                     false));
    r.push_back(make("audio.delayCompensation", Type::Bool, "Audio", "Delay Compensation",
                     "Live's Options > Delay Compensation: on, every track is delayed to line up "
                     "with the slowest chain (ADR-0172); off, nothing is compensated and Track "
                     "Delay is unavailable until it is on again (ADR-0203 d4; the plan's MX-04). "
                     "Drives Session::setDelayCompensation.",
                     true));
    r.push_back(choice("audio.linuxBackend", "Audio", "Linux backend",
                       "ALSA directly, or PipeWire through its JACK interface (ADR-0145 d4).",
                       {"ALSA", "PipeWire/JACK"}, "PipeWire/JACK"));
    r.push_back(make("audio.jackTransportSync", Type::Bool, "Audio", "JACK transport sync",
                     "Follow and drive the JACK transport (ADR-0145 d4).", false));

    // --- Record, Warp & Launch ----------------------------------------------------------------
    r.push_back(choice("record.quantize", "Record, Warp & Launch", "Record quantize",
                       "The quantize new recordings get, inherited by new tracks "
                       "(ADR-0132 d8).",
                       {"off", "1/4", "1/8", "1/8T", "1/8+1/8T", "1/16", "1/16T", "1/16+1/16T", "1/32"}, "1/16"));
    r.push_back(ranged("record.retrospectiveSeconds", Type::Int, "Record, Warp & Launch",
                       "Retrospective capture length",
                       "Seconds of armed or monitored input kept for Capture (ADR-0132 d9).",
                       30, 1, 600));
    r.push_back(make("record.importAutoWarp", Type::Bool, "Record, Warp & Launch", "Auto-Warp Long Samples",
                     "Warp audio on import. Off by default: warp when you ask (ADR-0132 d6).",
                     false));
    r.push_back(make("record.importEdgeFades", Type::Bool, "Record, Warp & Launch", "Create Fades on Clip Edges",
                     "Add short fades to new clip edges. Off by default (ADR-0132 d6, ADR-0283 d9).", false));

    // --- Tempo & MIDI, and controllers ------------------------------------------------------------
    r.push_back(make("midi.chaseNotes", Type::Bool, "Tempo & MIDI", "Chase MIDI Notes",
                     "Notes already sounding at the point playback starts are played, as Live's "
                     "Options > Chase MIDI Notes. Amends ADR-0155 d3 (ADR-0203).",
                     true));
    r.push_back(make("midi.chaseControllers", Type::Bool, "Tempo & MIDI", "Chase controllers",
                     "Send the controller values in effect when playback starts mid-song (R-15).",
                     true));
    r.push_back(make("midi.chasePitchBend", Type::Bool, "Tempo & MIDI", "Chase pitch bend",
                     "Send the pitch bend in effect when playback starts mid-song (R-15).", true));
    r.push_back(make("midi.chaseProgramChange", Type::Bool, "Tempo & MIDI", "Chase program change",
                     "Send the program in effect when playback starts mid-song (R-15).", true));
    r.push_back(make("midi.autoAddControllers", Type::Bool, "Tempo & MIDI", "Add controllers automatically",
                     "Recognise a connected control surface and set it up (R-14).", true));

    // --- Editing ------------------------------------------------------------------------
    r.push_back(choice("editing.modifierPreset", "Editing", "Modifier keys",
                       "Which DAW's modifier keys editing follows (R-22).",
                       {"live", "cubase", "bitwig"}, "live", true));
    r.push_back(make("editing.snapToGrid", Type::Bool, "Editing", "Snap to grid",
                     "Moves and resizes snap to the grid by default.", true, true));

    // --- Plug-Ins: paths and scanning are never the agent's. The scan always runs
    // out of process, with quarantine and a blocklist (R-17); there is no switch
    // (D-03 / A6-37, ADR-0203).
    r.push_back(make("plugins.preferClap", Type::Bool, "Plug-Ins", "Prefer CLAP",
                     "When a plug-in exists as CLAP and VST3, load the CLAP (R-18).", true));
    r.push_back(make("plugins.vst3Folders", Type::PathList, "Plug-Ins", "VST3 folders",
                     "Extra folders scanned for VST3 plug-ins.", Value::array()));
    r.push_back(make("plugins.clapFolders", Type::PathList, "Plug-Ins", "CLAP folders",
                     "Extra folders scanned for CLAP plug-ins, custom folders on Linux included "
                     "(ADR-0145 d4).",
                     Value::array()));
    r.push_back(make("plugins.lv2Folders", Type::PathList, "Plug-Ins", "LV2 folders",
                     "Extra folders scanned for LV2 plug-ins on Linux (ADR-0145 d4).",
                     Value::array()));

    // --- Library: paths are roles in a bundle (R-05) -------------------------------------
    r.push_back(make("library.userLibrary", Type::Path, "Library", "User Library",
                     "Your own presets, samples and clips. Leave empty to use the default User Library.", ""));
    r.push_back(make("library.contentFolders", Type::PathList, "Library", "Content folders",
                     "Sample and content folders the browser shows.", Value::array()));
    // The default record folder is files.recordFolder, on File & Folder (ADR-0203).

    // --- Privacy (a section of Licenses & Updates): opt-in, off (R-20) ---------------------------------------------------------
    r.push_back(make("privacy.crashReports", Type::Bool, "Licenses & Updates", "Send crash reports",
                     "Opt in to sending crash reports. Off by default (R-20).", false));
    r.push_back(make("privacy.usageStatistics", Type::Bool, "Licenses & Updates", "Send usage statistics",
                     "Opt in to anonymous usage statistics. Off by default (R-20).", false));

    // --- AI -----------------------------------------------------------------------------------------
    r.push_back(choice("agent.tier", "AI", "Agent tier",
                       "What the agent may do: observe, propose a changeset, or apply "
                       "(AI-AGENT 2). The agent can never change this itself.",
                       {"observe", "propose", "apply"}, "propose"));
    r.push_back(ranged("agent.maxOpsPerRequest", Type::Int, "AI", "Changes per request",
                       "The most ops one agent request may contain (AI-AGENT 6.6). Default "
                       "6000 (ADR-0203).",
                       6000, 1, 100000));

    catalogueSettings(r);

    // --- Project: rows in the .adi, changed by ops (R-03, R-26) -------------------------------
    r.push_back(project("project.name", Type::Text, "Project name",
                        "The project's name, shown in the title bar and snapshot names.", "",
                        "project.setName"));
    Setting rate = project("project.sampleRate", Type::Choice, "Sample rate",
                           "The project's sample rate, 44.1 to 768 kHz and nothing lower "
                           "(ADR-0157); the hardware follows it or resamples (ADR-0145 d3).",
                           48000, "project.setSampleRate");
    rate.choices = sampleRateLadder();
    r.push_back(std::move(rate));
    r.push_back(project("project.frameRate", Type::Text, "Frame rate",
                        "Video frame rate for timecode.", "25/1", "project.setFrameRate"));
    r.push_back(project("project.timecodeOrigin", Type::Int, "Timecode origin",
                        "Nanoseconds of timecode at the project's start.", 0,
                        "project.setTimecodeOrigin"));
    liveSections(r);
    return r;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

}  // namespace

const char* toString(Type t) {
    switch (t) {
        case Type::Bool:     return "bool";
        case Type::Int:      return "int";
        case Type::Real:     return "real";
        case Type::Text:     return "text";
        case Type::Choice:   return "choice";
        case Type::Path:     return "path";
        case Type::PathList: return "path list";
        case Type::Table:    return "table";
        case Type::Record:   return "record";
    }
    return "?";
}

const char* toString(Scope s) {
    switch (s) {
        case Scope::App:     return "App";
        case Scope::Project: return "Project";
        case Scope::Device:  return "Device";
    }
    return "?";
}

std::vector<Value> sampleRateLadder() {
    return {44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 705600, 768000};
}

bool graphWorkersEnabled(const Value& setting, int grantedFrames) noexcept {
    const auto* mode = setting.get_ptr<const Value::string_t*>();
    return grantedFrames >= kGraphWorkersMinimumFrames && (!mode || *mode != "off");
}

const std::vector<Setting>& registry() {
    static const std::vector<Setting> all = build();
    return all;
}

const Setting* find(std::string_view key) {
    for (const auto& s : registry())
        if (s.key == key) return &s;
    return nullptr;
}

std::vector<std::string> pages() {
    // ADR-0203 d11: Live's ten tabs in Live's order (Live 12 manual 2.3), then ADI's own.
    static const char* const live[] = {"Display & Input", "Theme & Colors", "Audio",
                                       "Link",            "Tempo & MIDI",   "File & Folder",
                                       "Library",         "Plug-Ins",       "Record, Warp & Launch",
                                       "Licenses & Updates"};
    std::vector<std::string> out;
    for (const char* tab : live)
        if (std::find_if(registry().begin(), registry().end(), [tab](const Setting& s) { return s.page == tab; }) !=
            registry().end())
            out.push_back(tab);
    for (const auto& s : registry())
        if (!s.page.empty() && std::find(out.begin(), out.end(), s.page) == out.end())
            out.push_back(s.page);
    return out;
}

std::vector<const Setting*> search(std::string_view query) {
    std::vector<std::string> words;
    std::string word;
    for (const char c : lower(query)) {
        if (c == ' ') {
            if (!word.empty()) words.push_back(word);
            word.clear();
        } else {
            word += c;
        }
    }
    if (!word.empty()) words.push_back(word);

    std::vector<const Setting*> out;
    if (words.empty()) return out;
    for (const auto& s : registry()) {
        if (s.page.empty()) continue;
        const std::string hay = lower(s.label + " " + s.help + " " + s.key + " " + s.page);
        bool all = true;
        for (const auto& w : words) all = all && hay.find(w) != std::string::npos;
        if (all) out.push_back(&s);
    }
    return out;
}

bool validate(const Setting& s, const Value& v, std::string& why) {
    const auto inRange = [&](double x) {
        if (s.max > s.min && (x < s.min || x > s.max)) {
            why = s.key + " must be between " + std::to_string(static_cast<long long>(s.min)) +
                  " and " + std::to_string(static_cast<long long>(s.max));
            return false;
        }
        return true;
    };
    switch (s.type) {
        case Type::Bool:
            if (v.is_boolean()) return true;
            why = s.key + " takes true or false";
            return false;
        case Type::Int:
            if (!v.is_number_integer()) { why = s.key + " takes a whole number"; return false; }
            return inRange(static_cast<double>(v.get<long long>()));
        case Type::Real:
            if (!v.is_number() || !std::isfinite(v.get<double>())) {
                why = s.key + " takes a finite number";
                return false;
            }
            return inRange(v.get<double>());
        case Type::Text:
        case Type::Path:
            if (v.is_string()) return !s.check || s.check(v, why);
            why = s.key + " takes text";
            return false;
        case Type::PathList:
            if (v.is_array() && std::all_of(v.begin(), v.end(), [](const Value& e) { return e.is_string(); }))
                return true;
            why = s.key + " takes a list of folders";
            return false;
        case Type::Table:
            if (!v.is_object()) { why = s.key + " takes a table of numbers keyed by text"; return false; }
            for (const auto& [name, e] : v.items()) {
                if (!e.is_number() || !std::isfinite(e.get<double>())) {
                    why = s.key + "[" + name + "] takes a finite number";
                    return false;
                }
                if (!inRange(e.get<double>())) return false;
            }
            return true;
        case Type::Record:
            if (!v.is_object()) { why = s.key + " takes a record"; return false; }
            return !s.check || s.check(v, why);
        case Type::Choice:
            if (std::find(s.choices.begin(), s.choices.end(), v) != s.choices.end()) return true;
            why = s.key + " does not offer " + v.dump();
            return false;
    }
    why = "unknown type";
    return false;
}

}  // namespace adi::settings
