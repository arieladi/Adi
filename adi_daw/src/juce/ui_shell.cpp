// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/json_reader.hpp"
#include "adi/track_audio_input.hpp"
#include "adi/track_audio_output.hpp"
#include "ui_shell.hpp"
#include "ui_midi_tools.hpp"
#include "adi/ui/time_ruler.hpp"
#include "adi/drum_pad.hpp"
#include "adi/mix_functions.hpp"
#include "adi/consolidate.hpp"
#include "adi/engine/midi_input_route.hpp"
#include "adi/engine/plan.hpp"
#include "adi/ui/playback_problems.hpp"
#include "adi/automation_splice_store.hpp"
#include "adi/op_transaction_resources_detail.hpp"
#include "adi/track_image.hpp"
#include "adi/media/media_ops.hpp"
#include "ui_computer_midi_keys.hpp"
#include "ui_controls.hpp"
#include "ui_floating.hpp"
#include "adi/ui/audio_drop.hpp"
#include "adi/row_ids.hpp"
#include "adi/interchange/midi_clip_file.hpp"
#include "adi/clip_image.hpp"
#include "adi/auto_filter_scale.hpp"
#include "adi/ui/clip_edits.hpp"
#include "adi/ui/cue_edits.hpp"
#include "adi/ui/fade_edits.hpp"
#include "adi/fade_commands.hpp"
#include "adi/ui/meter_edits.hpp"
#include "adi/ui/meters.hpp"
#include "adi/ui/midi_tracks.hpp"
#include "adi/ui/project_document.hpp"
#include "adi/ui/recording_edits.hpp"
#include "adi/ui/send_edits.hpp"
#include "adi/ui/tempo_edits.hpp"
#include "adi/ui/track_edits.hpp"
#include "adi/ui/routing_commit.hpp"
#include "adi/ui/return_hearing.hpp"
#include "adi/store.hpp"
#include "adi/controller_lanes.hpp"
#include "adi/edit_rows.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <sqlite3.h>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
// Keep Windows macros (including near, far and small) out of the shared key header.
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <array>
#endif
namespace adi::ui {
#if JUCE_WINDOWS
// Standard PC scan codes for the physical A–Z positions on a US keyboard.
constexpr std::array<UINT, 26> computerMidiScans{
    0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
    0x31, 0x18, 0x19, 0x10, 0x13, 0x1f, 0x14, 0x16, 0x2f, 0x11, 0x2d, 0x15, 0x2c,
};
bool windowsMidiLetterDown(int letter) noexcept {
    const auto scan = computerMidiScans[static_cast<std::size_t>(letter - 'a')];
    const auto virtualKey = MapVirtualKeyExW(scan, MAPVK_VSC_TO_VK_EX, GetKeyboardLayout(0));
    return (GetAsyncKeyState(static_cast<int>(virtualKey)) & 0x8000) != 0;
}

bool activeLayoutIsNonLatin() noexcept {
    const auto layout = GetKeyboardLayout(0);
    const auto mapped = MapVirtualKeyExW('A', MAPVK_VK_TO_CHAR, layout) & 0xffffu;
    return nonLatinPhysicalLetter(static_cast<juce::juce_wchar>(mapped)) != 0;
}
#endif

int computerMidiKeyCode(const juce::KeyPress &key) noexcept {
    const auto text = key.getTextCharacter();
    const auto code = key.getKeyCode();
    const auto sample = text >= juce::juce_wchar{32}
                            ? text
                            : (code >= 32 && code <= 0xffff ? static_cast<juce::juce_wchar>(code) : text);
#if JUCE_WINDOWS
    if (sample > juce::juce_wchar{0} && sample <= juce::juce_wchar{0xffff}) {
        const auto layout = GetKeyboardLayout(0);
        const auto translated = VkKeyScanExW(static_cast<wchar_t>(sample), layout);
        if (translated != -1) {
            const auto scan = MapVirtualKeyExW(static_cast<UINT>(translated) & 0xffu, MAPVK_VK_TO_VSC, layout);
            const auto physical = std::find(computerMidiScans.begin(), computerMidiScans.end(), scan);
            if (physical != computerMidiScans.end())
                return 'a' + static_cast<int>(physical - computerMidiScans.begin());
        }
    }
#endif
    if (const int mapped = nonLatinPhysicalLetter(sample); mapped != 0)
        return mapped;
    return code;
}

// True when the active keyboard layout requires Shift (without Ctrl/Alt) to type top-row digit '0'..'9'
// (for example French/Belgian AZERTY, Czech, or Slovak). Used when Ctrl/Alt suppresses WM_CHAR on Windows.
bool digitNeedsShiftOnActiveLayout(int code) noexcept {
    if (code < '0' || code > '9')
        return false;
#if JUCE_WINDOWS
    const auto translated = VkKeyScanExW(static_cast<wchar_t>(code), GetKeyboardLayout(0));
    return translated != -1 && (translated & 0xff) == code && (translated & 0x0100) != 0 && (translated & 0x0600) == 0;
#else
    return false;
#endif
}

namespace {
bool hasSeparateCueOutput(const engine::OutputChannelMap &outputs, const Store &store) {
    // As in the choosers, older songs can only store conventional stereo pairs.
    const bool staged = hasTrackAudioOutputStorage(store);
    bool found = false;
    for (int first = 0; first < engine::OutputChannelMap::maximumChannels; ++first) {
        // Prefer the shortest destination and skip both channels of a chosen pair.
        const bool mono = staged && outputs.packedMono(first) >= 0;
        if (!mono && ((!staged && first % 2 != 0) || !outputs.pairConfigured(first) || outputs.packedPair(first) < 0))
            continue;
        if (found) return true;
        found = true;
        if (!mono) ++first;
    }
    return false;
}
// SC-168: keep playback, navigation, selection and copying available in a newer major.
constexpr auto kNewerProjectReason = "This project was made by a newer ADI and opened read-only.";
bool newerProjectEdit(AdiRootComponent &root, int id) {
    if (root.editStore().schemaMajor() <= kSchemaMajor)
        return false;
    using C = AppCommands;
    const std::string_view category = C::category(id);
    if (category == "Edit")
        return id != C::Copy && id != C::CopyTime && id != C::SelectAll && id != C::SelectLoop &&
               id != C::InvertSelection;
    if (category == "Transport")
        return id != C::PlayStop && id != C::Stop && id != C::ContinuePlay && id != C::GoStart &&
               id != C::PlaySelection;
    return category == "Create" || (category == "Mixer" && id != C::FocusMixer) ||
           id == C::TakeSnapshot || id == C::CollectAllAndSave || id == C::ReverseAudio ||
           id == C::CueSwitches || id == C::SoloSwitches || id == C::SoloInPlace ||
           id == C::HotSwap || id == C::DrawMode;
}
bool midiToolsFocused(const ClipViewPanel &panel) {
    const auto *tools = panel.midiTools();
    return tools && tools->isShowing() && tools->hasKeyboardFocus(true);
}
bool deviceOrTrackEditCommand(int id) noexcept {
    return AppCommands::clipboardOrTimeCommand(id) ||
           id == AppCommands::RenameTrack || id == AppCommands::DeleteTrack;
}
bool toolWindowFocused(const AdiRootComponent &root) {
    return root.pluginHost && root.pluginHost->blocksSongEditFocused();
}
bool textInputFocused(const AdiRootComponent &root) {
    auto *focused = juce::Component::getCurrentlyFocusedComponent();
    const auto *target = dynamic_cast<const juce::TextInputTarget *>(focused);
    if (!target || !target->isTextInputActive())
        return false;
    return root.isParentOf(focused) || root.mixViewPanel.isParentOf(focused);
}
bool blocksKeyWhileTyping(int id) noexcept {
    using C = AppCommands;
    if (id == C::SearchBrowser || id == C::FocusMixer || id == C::BrowserBack || id == C::BrowserForward)
        return false;
    const std::string_view cat = C::category(id);
    if (cat == "Edit" || cat == "Create" || cat == "Transport" ||
        cat == "Arrangement" || cat == "Mixer" || cat == "Browser")
        return true;
    return id == C::DrawMode || id == C::AutomationMode || id == C::MidiMap ||
           id == C::ZoomToSelection || id == C::ZoomBack ||
           id == C::OptimizeWidth || id == C::OptimizeHeight || id == C::AutoZoom ||
           (id >= C::NarrowGrid && id <= C::FixedGrid) ||
           (id >= C::FoldToNotes && id <= C::HighlightScales);
}
// SC-681: these panels handle their own edits. A shortcut they pass on must leave the song alone.
bool blocksSongClipboard(const AdiRootComponent &root, int id) {
    // A Stack tile owns device edits, but never the Arrangement's time selection.
    if (id >= AppCommands::CutTime && id <= AppCommands::InsertSilence && root.mixViewPanel.stack.hasDeviceContext())
        return true;
    return AppCommands::clipboardOrTimeCommand(id) &&
           ((root.browser.isShowing() && root.browser.hasKeyboardFocus(true)) ||
            (root.grooves.isShowing() && root.grooves.hasKeyboardFocus(true)) ||
            midiToolsFocused(root.clipView) ||
            (root.undoHistory.isShowing() && root.undoHistory.hasKeyboardFocus(true)) ||
            (root.clipView.sample.isShowing() && root.clipView.sample.hasKeyboardFocus(true)) ||
            (root.clipView.audioEnvelopes.isShowing() && root.clipView.audioEnvelopes.hasKeyboardFocus(true)) ||
            (root.clipView.envelopes.isShowing() && root.clipView.envelopes.hasKeyboardFocus(true)) ||
            toolWindowFocused(root) || textInputFocused(root));
}
// SC-258 provisional policy pending a Live 12 reading of Undo during Arrangement Record.
constexpr bool kHoldHistoryUntilArrangementTakeLands = true;
constexpr auto kRecordingHistoryMessage = "Undo and Redo are available after the current take finishes.";
// SC-683: the recorders end a take when the loop or the punch window changes under it. Until they
// can carry on across it, these edits wait for the take to finish.
constexpr auto kRecordingLoopMessage = "Loop, Punch and the loop brace can be changed after the current take finishes.";
bool changesRecordingWindow(const std::vector<OpRequest> &ops) {
    return std::any_of(ops.begin(), ops.end(), [](const OpRequest &op) {
        return op.opType == "arranger.setLoopRange" || op.opType == "transport.setLoopEnabled" ||
               op.opType == "transport.setPunch";
    });
}
// SC-692: Insert Silence, Delete Time and a time-selection move with Link Loop to Selection on carry
// the loop window inside the arrangement edit: the brace's row, or the Loop switch Delete Time turns
// off. An edit that leaves the window as it is stays allowed.
bool editMovesRecordingWindow(const std::vector<OpRequest> &ops, const TransportSettings &transport) {
    return std::any_of(ops.begin(), ops.end(), [&](const OpRequest &op) {
        if (op.opType == "transport.setLoopEnabled")
            return op.payload.value("on", transport.loopEnabled) != transport.loopEnabled;
        if (op.opType == "arranger.setLoopRange" || op.opType == "transport.setPunch")
            return true;
        if (op.opType != "arranger.splice")
            return false;
        if (op.payload.contains("loop"))
            return true;
        const auto changes = op.payload.find("changes");
        return changes != op.payload.end() && changes->is_array() &&
               std::any_of(changes->begin(), changes->end(), [](const Payload &change) {
                   return change.value("table", std::string{}) == "extensions" &&
                          (arranger_loop::isLoopRow(change.value("before", Payload{})) ||
                           arranger_loop::isLoopRow(change.value("after", Payload{})));
               });
    });
}
constexpr int kRecentProjectLimit = 12;
// Interface zoom steps per window. PROVISIONAL: Live's own list is to be
// measured (ADR-0203 d26); 100 % is the start and the steps are symmetric.
bool audioDestination(const rows::Track &track, const rows::Track &target) {
    if (track.id == target.id || track.kind == "master" || track.kind == "vca")
        return false;
    if (track.kind == "return" && track.parentId)
        return *track.parentId == target.id && target.kind == "group";
    return target.kind == "master" || target.kind == "audio" || target.kind == "instrument" ||
           target.kind == "group" || target.kind == "return";
}

using AudioTrackLinks = std::vector<std::vector<std::size_t>>;
enum class AudioRouteDirection { Upstream, Downstream };

AudioTrackLinks audioTrackLinks(const engine::GraphPlan &plan, const rows::Model &model, AudioRouteDirection direction) {
    AudioTrackLinks links(plan.nodes.size());
    const auto add = [&](std::size_t from, std::size_t to) {
        if (direction == AudioRouteDirection::Upstream)
            links[to].push_back(from);
        else
            links[from].push_back(to);
    };
    // Device keys end inside a chain and return self-sends close outside the graph order.
    for (const auto &edge : plan.edges)
        if (!edge.feedback && edge.keyDevice == 0)
            add(edge.from, edge.to);
    // MIDI To orders the chains too, even though it passes no audio.
    for (const auto &track : model.tracks) {
        if (!track.midiTrackOutput) continue;
        const auto from = plan.indexOf(track.id), to = plan.indexOf(track.midiTrackOutput->destination);
        if (from && to)
            add(*from, *to);
    }
    // Audio From monitoring creates dependencies in the realised graph.
    for (const auto &[receiver, input] : plan.trackInputs) {
        const auto from = plan.indexOf(input.sourceTrack), to = plan.indexOf(receiver);
        if (from && to)
            add(*from, *to);
    }
    return links;
}

std::vector<bool> reachableAudioTracks(const AudioTrackLinks &links, std::size_t start) {
    std::vector<bool> visited(links.size(), false);
    std::vector<std::size_t> visit{start};
    visited[start] = true;
    for (std::size_t at = 0; at < visit.size(); ++at)
        for (const auto next : links[visit[at]])
            if (!visited[next]) {
                visited[next] = true;
                visit.push_back(next);
            }
    return visited;
}

std::int64_t defaultAudioDestination(const rows::Model &model, const rows::Track &track) {
    if (track.parentId)
        return *track.parentId;
    std::int64_t main = 0;
    for (const auto &target : model.tracks)
        if (target.kind == "master" && (main == 0 || target.id < main))
            main = target.id;
    return main;
}
bool flag(const settings::AppSettings &s, const char *key, bool fallback) {
    const auto v = s.get(key);
    return v.is_boolean() ? v.get<bool>() : fallback;
}
} // namespace
AppCommands::AppCommands(settings::AppSettings &settings) : settings_(settings) {
    recentProjects_.setMaxNumberOfItems(kRecentProjectLimit);
    if (const auto directory = settings_.file().parent_path().u8string(); !directory.empty()) {
        recentProjectsFile_ = juce::File(juce::String::fromUTF8(reinterpret_cast<const char *>(directory.c_str())))
                                  .getChildFile("recent-projects.json");
        const auto recent = json_reader::parseOrDiscard(recentProjectsFile_.loadFileAsString().toStdString());
        if (recent.is_array()) {
            for (auto i = std::min(recent.size(), static_cast<std::size_t>(kRecentProjectLimit)); i > 0; --i) {
                const auto &value = recent[i - 1];
                if (!value.is_string())
                    continue;
                const auto path = juce::String::fromUTF8(value.get_ref<const std::string &>().c_str());
                if (juce::File::isAbsolutePath(path))
                    recentProjects_.addFile(juce::File(path));
            }
        }
    }
    manager.setFirstCommandTarget(this);
    reload();
}
void AppCommands::saveRecentProjects() {
    if (recentProjectsFile_ == juce::File{} || !recentProjectsFile_.getParentDirectory().createDirectory().wasOk())
        return;
    juce::Array<juce::var> paths;
    for (int i = 0; i < recentProjects_.getNumFiles(); ++i)
        paths.add(recentProjects_.getFile(i).getFullPathName());
    (void)recentProjectsFile_.replaceWithText(juce::JSON::toString(juce::var(std::move(paths))));
}
StartupSong startupSong(const settings::AppSettings &settings, const juce::File &lastProject) {
    const auto mode = settings.get("files.openOnStart");
    if (mode == "lastProject" && lastProject.existsAsFile())
        return {media::pathFromUtf8(lastProject.getFullPathName().toStdString()), false};
    if (mode == "template")
        return {media::pathFromUtf8(settings.get("files.startTemplate").get<std::string>()), true};
    return {};
}
void AppCommands::rememberProject(const juce::File &file) {
    if (recentProjects_.getFile(0) == file)
        return;
    recentProjects_.addFile(file);
    saveRecentProjects();
}
void AppCommands::clearRecentProjects(bool onlyUnavailable) {
    if (onlyUnavailable) {
        for (int i = recentProjects_.getNumFiles(); i-- > 0;)
            if (const auto file = recentProjects_.getFile(i); !file.existsAsFile())
                recentProjects_.removeFile(file);
    } else {
        recentProjects_.clear();
    }
    saveRecentProjects();
}
void AppCommands::reload() {
    live_ = settings_.get("shortcuts.preset") == "live";
    infoView_ = flag(settings_, "lookfeel.showInfoView", true);
    browserPreviewEnabled_ = flag(settings_, settings::kBrowserPreviewEnabledKey, settings::kBrowserPreviewStartsEnabled);
    tooltips_ = flag(settings_, "lookfeel.showTooltips", true);
    const auto delay = settings_.get("lookfeel.tooltipDelayMs");
    tooltipDelayMs_ = delay.is_number_integer() ? delay.get<int>() : 600;
    zoomOnSelection_ = flag(settings_, "lookfeel.zoomOnSelection", true);
    zoomInRuler_ = flag(settings_, "editing.zoomInRuler", true);
    multiplePluginWindows_ = flag(settings_, "plugins.multipleWindows", false);
    autoHidePluginWindows_ = flag(settings_, "plugins.autoHideWindows", true);
    autoOpenPluginWindows_ = flag(settings_, "plugins.autoOpenWindows", true);
    pluginWindowsOnTop_ = flag(settings_, "plugins.editorsAlwaysOnTop", true);
    tabMovesFocus_ = flag(settings_, "lookfeel.tabMovesFocus", false);
    delayCompensation_ = flag(settings_, "audio.delayCompensation", true);
    envelopesLocked_ = !flag(settings_, "editing.automationFollowsClips", true);
    chaseMidiNotes_ = flag(settings_, "midi.chaseNotes", true);
    chaseMidiControllers_ = flag(settings_, "midi.chaseControllers", true);
    chaseMidiPitchBend_ = flag(settings_, "midi.chasePitchBend", true);
    chaseMidiProgramChange_ = flag(settings_, "midi.chaseProgramChange", true);
    automationArmed_ = flag(settings_, settings::kAutomationArmedKey, true);
    wrapTab_ = flag(settings_, "lookfeel.wrapTabNavigation", true);
    arrowKeysMoveClips_ = flag(settings_, "editing.arrowKeysMoveClips", true);
    followByPage_ = settings_.get("lookfeel.followMode") != "scroll";
    exclusiveSolo_ = flag(settings_, "record.exclusiveSolo", true);
    exclusiveArm_ = flag(settings_, "record.exclusiveArm", true);
    startPlaybackWithRecord_ = flag(settings_, "record.startPlaybackWithRecord", true);
    const auto armOnSelect = settings_.get("record.autoArmOnSelect");
    const auto nextArm = armOnSelect == "all" ? SelectionArm::All
                         : armOnSelect == "instrumentAndMidi" ? SelectionArm::Midi : SelectionArm::None;
    const bool armModeChanged = std::exchange(selectionArm_, nextArm) != nextArm;
    if (const auto quantize = settings_.get("record.quantize"); quantize.is_string())
        recordingDefaults_.quantize = quantize.get<std::string>();
    recordingDefaults_.keepMonitoringLatency = flag(settings_, "audio.keepMonitoringLatency", true);
    if (const auto tempo = settings_.get("music.defaultTempo");
        tempo.is_number() && std::isfinite(tempo.get<double>()) && tempo.get<double>() >= 20.0 &&
        tempo.get<double>() <= 999.0) {
        recordingDefaults_.defaultTempo = tempo.get<double>();
    } else {
        recordingDefaults_.defaultTempo = 120.0;
    }
    if (const auto sig = settings_.get("music.defaultTimeSignature"); sig.is_string()) {
        if (const auto parsed = parseMeter(sig.get<std::string>())) {
            recordingDefaults_.defaultTimeSigNumerator = parsed->numerator;
            recordingDefaults_.defaultTimeSigDenominator = parsed->denominator;
        } else {
            recordingDefaults_.defaultTimeSigNumerator = 4;
            recordingDefaults_.defaultTimeSigDenominator = 4;
        }
    } else {
        recordingDefaults_.defaultTimeSigNumerator = 4;
        recordingDefaults_.defaultTimeSigDenominator = 4;
    }
    linkLoop_ = flag(settings_, "editing.linkLoopToSelection", false);
    splitAll_ = flag(settings_, "editing.splitAllWithNoSelection", false);
    // Appearance is shared by the windows. Existing "os" profiles resolve to Dark.
    const auto word = [this](const char *key) {
        const auto v = settings_.get(key);
        return v.is_string() ? v.get<std::string>() : std::string{};
    };
    const auto contrast = settings_.get("lookfeel.contrast");
    if (look::apply(themeFromSetting(word("lookfeel.theme")), densityFromSetting(word("lookfeel.density")),
                    contrast.is_number_integer() ? contrast.get<int>() : 0))
        for (int i = 0; i < juce::Desktop::getInstance().getNumComponents(); ++i)
            if (auto *c = juce::Desktop::getInstance().getComponent(i))
                c->repaint();
    // A preset changes default keys, so the old registrations go first.
    manager.clearCommands();
    manager.registerAllCommandsForTarget(this);
    manager.getKeyMappings()->resetToDefaultMappings();
    // WIN-04: the user's own keys on top, after every reload, so a Settings change or a preset switch
    // keeps them: a stable id mapped to chord texts, an empty list for none (shortcuts.overrides).
    if (const auto overrides = settings_.get("shortcuts.overrides"); overrides.is_object())
        for (const auto &[stable, chords] : overrides.items()) {
            const int command = commandFor(stable);
            if (command == 0 || !chords.is_array())
                continue;
            auto *mappings = manager.getKeyMappings();
            mappings->clearAllKeyPresses(command);
            for (const auto &chord : chords)
                if (chord.is_string())
                    if (const auto key = parseChord(chord.get<std::string>()))
                        mappings->addKeyPress(command, *key);
        }
    if (active_) {
        if (armModeChanged)
            active_->refreshSelectionArming();
        active_->clipView.repaint();
        if (!active_->browser.search.isEmpty())
            active_->browser.refreshResults();
    }
}
settings::Value AppCommands::userKeys() const {
    auto out = settings::Value::object();
    const auto *mappings = manager.getKeyMappings();
    for (int id = PlayStop; id <= LastId; ++id) {
        juce::ApplicationCommandInfo info(id);
        const_cast<AppCommands *>(this)->getCommandInfo(id, info);
        std::vector<std::string> mine, theirs;
        for (const auto &k : mappings->getKeyPressesAssignedToCommand(id))
            mine.push_back(chordText(k));
        for (const auto &k : info.defaultKeypresses)
            theirs.push_back(chordText(k));
        std::sort(mine.begin(), mine.end());
        std::sort(theirs.begin(), theirs.end());
        if (mine != theirs)
            out[stableId(id)] = mine;
    }
    return out;
}
bool AppCommands::storeUserKeys(std::string &why) {
    const auto held = settings_.get("shortcuts.overrides");
    auto keys = userKeys();
    if (held.is_object()) {
        const auto *mappings = manager.getKeyMappings();
        for (const auto &[stable, chords] : held.items()) {
            const int command = commandFor(stable);
            // A stable id this build does not know (a later build's command) keeps its keys.
            if (command == 0) {
                keys[stable] = chords;
                continue;
            }
            // A held entry the command still has keeps its place even where it equals the preset's keys,
            // so reload()'s own change messages, or a preset whose keys match, never drop it.
            std::vector<std::string> now, kept;
            for (const auto &k : mappings->getKeyPressesAssignedToCommand(command))
                now.push_back(chordText(k));
            if (chords.is_array())
                for (const auto &chord : chords)
                    if (chord.is_string())
                        kept.push_back(chord.get<std::string>());
            std::sort(now.begin(), now.end());
            std::sort(kept.begin(), kept.end());
            if (now == kept && !keys.contains(stable))
                keys[stable] = chords;
        }
    }
    if (keys == held)
        return true;
    return settings_.set("shortcuts.overrides", keys, {}, why) && settings_.save(why);
}
ShortcutsPage::ShortcutsPage(AppCommands &commands)
    : commands_(commands), editor_(*commands.manager.getKeyMappings(), true) {
    // setColours, not setColour: only it reaches the editor's tree, which fills most of it.
    editor_.setColours(look::panel, look::text);
    addAndMakeVisible(editor_);
    commands_.manager.getKeyMappings()->addChangeListener(this);
    setSize(560, kHeight);
}
ShortcutsPage::~ShortcutsPage() { commands_.manager.getKeyMappings()->removeChangeListener(this); }
void ShortcutsPage::paint(juce::Graphics &g) {
    if (error_.empty())
        return;
    g.setColour(look::textDim);
    g.setFont(look::font(look::fontBody));
    g.drawText(juce::String::fromUTF8(error_.c_str()), getLocalBounds().removeFromBottom(kErrorHeight).reduced(17, 0),
               juce::Justification::centredLeft, true);
}
void ShortcutsPage::resized() { editor_.setBounds(getLocalBounds().withTrimmedBottom(kErrorHeight)); }
void ShortcutsPage::store() {
    std::string why;
    const bool ok = commands_.storeUserKeys(why);
    const std::string said = ok ? std::string() : "Your keys were not saved: " + why;
    if (said != error_) {
        error_ = said;
        repaint();
    }
}
void ShortcutsPage::changeListenerCallback(juce::ChangeBroadcaster *) { store(); }
namespace {
struct StableEntry {
    const char *id;
    const char *category;
};
const StableEntry *stableEntry(int id) noexcept {
    static constexpr auto table = std::to_array<StableEntry>({
        {"transport.play-stop", "Transport"}, // PlayStop
        {"transport.stop", "Transport"}, // Stop
        {"edit.undo", "Edit"}, // Undo
        {"edit.redo", "Edit"}, // Redo
        {"view.swap-panels", "View"}, // SwapPanels
        {"view.browser", "View"}, // ToggleBrowser
        {"arrangement.mixer", "View"}, // ToggleMixer
        {"view.device-view", "View"}, // ToggleDeviceView
        {"view.info-view", "View"}, // ToggleInfoView
        {"view.zoom-in", "View"}, // ZoomIn
        {"view.zoom-out", "View"}, // ZoomOut
        {"file.new-project", "File"}, // NewProject
        {"file.open-project", "File"}, // OpenProject
        {"file.take-snapshot", "File"}, // TakeSnapshot
        {"file.save-as", "File"}, // SaveAs
        {"options.settings", "Options"}, // Settings
        {"arrangement.time-zoom-in", "Arrangement"}, // TimeZoomIn
        {"arrangement.time-zoom-out", "Arrangement"}, // TimeZoomOut
        {"view.zoom-to-selection", "View"}, // ZoomToSelection
        {"view.zoom-back", "View"}, // ZoomBack
        {"view.optimize-width", "View"}, // OptimizeWidth
        {"view.optimize-height", "View"}, // OptimizeHeight
        {"transport.go-start", "Transport"}, // GoStart
        {"transport.continue-play", "Transport"}, // ContinuePlay
        {"create.insert-audio-track", "Create"}, // InsertAudioTrack
        {"create.insert-midi-track", "Create"}, // InsertMidiTrack
        {"edit.delete-track", "Edit"}, // DeleteTrack
        {"edit.rename-track", "Edit"}, // RenameTrack
        {"view.mixer-view", "View"}, // ToggleMixerView
        {"view.show-channel-eq", "View"}, // ShowChannelEq
        {"file.quit", "File"}, // Quit
        {"navigate.focus-control-bar", "Navigate"}, // FocusControlBar
        {"navigate.focus-arrangement", "Navigate"}, // FocusArrangement
        {"navigate.focus-device-view", "Navigate"}, // FocusDeviceView
        {"navigate.focus-browser", "Navigate"}, // FocusBrowser
        {"arrangement.search-browser", "Arrangement"}, // SearchBrowser
        {"navigate.tab-moves-focus", "Navigate"}, // TabMovesFocus
        {"options.follow", "Options"}, // Follow
        {"arrangement.insert-marker-to-playhead", "Arrangement"}, // InsertMarkerToPlayhead
        {"arrangement.grow-tracks", "Arrangement"}, // GrowTracks
        {"arrangement.shrink-tracks", "Arrangement"}, // ShrinkTracks
        {"mixer.focus-mixer", "Mixer"}, // FocusMixer
        {"navigate.next-neighbor", "Navigate"}, // NextNeighbor
        {"navigate.previous-neighbor", "Navigate"}, // PreviousNeighbor
        {"view.full-screen", "View"}, // FullScreen
        {"view.overview", "View"}, // ToggleOverview
        {"arrangement.in-out", "Arrangement"}, // ToggleInOut
        {"options.narrow-grid", "Options"}, // NarrowGrid
        {"options.widen-grid", "Options"}, // WidenGrid
        {"options.triplet-grid", "Options"}, // TripletGrid
        {"options.snap-to-grid", "Options"}, // SnapToGrid
        {"options.fixed-grid", "Options"}, // FixedGrid
        {"navigate.wrap-tab-navigation", "Navigate"}, // WrapTabNavigation
        {"view.large-tracks", "View"}, // LargeTracks
        {"edit.group-tracks", "Edit"}, // GroupTracks
        {"edit.ungroup-tracks", "Edit"}, // UngroupTracks
        {"view.mix-view", "View"}, // ToggleMixView
        {"view.detach-mix-view", "View"}, // DetachMixView
        {"view.reference-track", "View"}, // ToggleReferenceTrack
        {"view.play-reference", "View"}, // PlayReference
        {"edit.select-all", "Edit"}, // SelectAll
        {"create.insert-return-track", "Create"}, // InsertReturnTrack
        {"arrangement.return-tracks", "View"}, // ToggleReturnTracks
        {"arrangement.sends", "View"}, // ToggleSends
        {"arrangement.mixer-in-out", "View"}, // ToggleMixerInOut
        {"mixer.solo-selected", "Mixer"}, // SoloSelected
        {"mixer.deactivate-selected", "Mixer"}, // DeactivateSelected
        {"mixer.activate-track-1", "Mixer"}, // ActivateTrack1
        {"mixer.activate-track-2", "Mixer"}, // ActivateTrack2
        {"mixer.activate-track-3", "Mixer"}, // ActivateTrack3
        {"mixer.activate-track-4", "Mixer"}, // ActivateTrack4
        {"mixer.activate-track-5", "Mixer"}, // ActivateTrack5
        {"mixer.activate-track-6", "Mixer"}, // ActivateTrack6
        {"mixer.activate-track-7", "Mixer"}, // ActivateTrack7
        {"mixer.activate-track-8", "Mixer"}, // ActivateTrack8
        {"arrangement.mixer-sends", "View"}, // ToggleMixerSends
        {"create.insert-time-signature-change", "Create"}, // InsertTimeSignatureChange
        {"options.solo-in-place", "Options"}, // SoloInPlace
        {"arrangement.track-options", "Arrangement"}, // ToggleTrackOptions
        {"arrangement.mixer-track-options", "View"}, // ToggleMixerTrackOptions
        {"transport.metronome", "Transport"}, // Metronome
        {"edit.loop-selection", "Edit"}, // LoopSelection
        {"edit.select-loop", "Edit"}, // SelectLoop
        {"create.add-locator", "Create"}, // AddLocator
        {"create.delete-locator", "Create"}, // DeleteLocator
        {"edit.edit-info-text", "Edit"}, // EditInfoText
        {"view.undo-history", "View"}, // UndoHistory
        {"file.save-copy", "File"}, // SaveCopy
        {"file.collect-all-and-save", "File"}, // CollectAllAndSave
        {"file.collect-and-export", "File"}, // CollectAndExport
        {"edit.cut", "Edit"}, // Cut
        {"edit.copy", "Edit"}, // Copy
        {"edit.paste", "Edit"}, // Paste
        {"edit.duplicate", "Edit"}, // Duplicate
        {"view.plugin-windows", "View"}, // TogglePluginWindows
        {"edit.split", "Edit"}, // Split
        {"view.clip-view", "View"}, // ToggleClipView
        {"create.insert-midi-clip", "Create"}, // InsertMidiClip
        {"edit.cut-time", "Edit"}, // CutTime
        {"edit.copy-time", "Edit"}, // CopyTime
        {"edit.paste-time", "Edit"}, // PasteTime
        {"edit.duplicate-time", "Edit"}, // DuplicateTime
        {"edit.delete-time", "Edit"}, // DeleteTime
        {"edit.insert-silence", "Edit"}, // InsertSilence
        {"create.create-fade", "Create"}, // CreateFade
        {"create.delete-fades", "Create"}, // DeleteFades
        {"edit.invert-selection", "Edit"}, // InvertSelection
        {"edit.quantize", "Edit"}, // Quantize
        {"edit.quantize-settings", "Edit"}, // QuantizeSettings
        {"edit.crop-clip", "Edit"}, // CropClip
        {"view.expand-clip-view", "View"}, // ExpandClipView
        {"view.fold-to-notes", "View"}, // FoldToNotes
        {"view.fold-to-scale", "View"}, // FoldToScale
        {"view.highlight-scales", "View"}, // HighlightScales
        {"options.draw-mode", "Options"}, // DrawMode
        {"view.arrange-panels-automatically", "View"}, // ArrangePanelsAutomatically
        {"view.arrange-panels-horizontally", "View"}, // ArrangePanelsHorizontally
        {"view.arrange-panels-vertically", "View"}, // ArrangePanelsVertically
        {"navigate.focus-clip-view", "Navigate"}, // FocusClipView
        {"edit.fit-to-time-range", "Edit"}, // FitToTimeRange
        {"transport.arrangement-record", "Transport"}, // ArrangementRecord
        {"file.export-audio", "File"}, // ExportAudio
        {"options.delay-compensation", "Options"}, // DelayCompensation
        {"options.solo-switches", "Options"}, // SoloSwitches
        {"options.cue-switches", "Options"}, // CueSwitches
        {"help.manual", "Help"}, // HelpManual
        {"help.keyboard-shortcuts", "Help"}, // KeyboardReference
        {"view.automation-mode", "View"}, // AutomationMode
        {"edit.delete-automation", "Edit"}, // DeleteAutomation
        {"mixer.arm-selected", "Mixer"}, // ArmSelected
        {"arrangement.track-mixer", "View"}, // ToggleTrackMixer
        {"view.switch-detail-view", "View"}, // SwitchDetailView
        {"transport.arrangement-record-alternate", "Transport"}, // ArrangementRecordAlternate
        {"options.computer-midi-keyboard", "Options"}, // ComputerMidiKeyboard
        {"create.import-midi-file", "Create"}, // ImportMidiFile
        {"file.export-midi-clip", "File"}, // ExportMidiClip
        {"help.about", "Help"}, // About
        {"create.import-audio-file", "Create"}, // ImportAudioFile
        {"browser.toggle-preview", "Browser"}, // ToggleBrowserPreview
        {"browser.preview-selected", "Browser"}, // PreviewSelected
        {"browser.hot-swap", "Browser"}, // HotSwap
        {"file.manage-project-files", "File"}, // ManageProjectFiles
        {"browser.toggle-favorite", "Browser"},
        {"browser.toggle-collection-red", "Browser"},
        {"browser.toggle-collection-orange", "Browser"},
        {"browser.toggle-collection-yellow", "Browser"},
        {"browser.toggle-collection-green", "Browser"},
        {"browser.toggle-collection-blue", "Browser"},
        {"browser.toggle-collection-purple", "Browser"},
        {"browser.toggle-collection-gray", "Browser"},
        {"arrangement.reverse-audio", "Arrangement"}, // ReverseAudio
        {"options.lock-envelopes", "Options"}, // LockEnvelopes
        {"file.open-backup", "File"}, // OpenBackup
        {"edit.consolidate", "Edit"}, // ConsolidateMidi
        {"options.audio-engine", "Options"}, // AudioEngine
        {"browser.back", "Browser"}, // BrowserBack
        {"browser.forward", "Browser"}, // BrowserForward
        {"arrangement.clip-volume-curve", "Arrangement"}, // ToggleClipVolumeCurve
        {"arrangement.previous-locator", "Arrangement"}, // PreviousLocator
        {"arrangement.next-locator", "Arrangement"}, // NextLocator
        {"options.chase-midi-notes", "Options"}, // ChaseMidiNotes
        {"navigate.focus-clip-panels", "Navigate"}, // FocusClipPanels
        {"transport.play-selection", "Transport"}, // PlaySelection
        {"arrangement.show-take-lanes", "Arrangement"}, // ShowTakeLanes
        {"create.insert-take-lane", "Create"}, // InsertTakeLane
        {"view.performance-impact", "View"}, // TogglePerformanceImpact
        {"edit.freeze-track", "Edit"},
        {"edit.bounce-to-new-track", "Edit"},
        {"edit.compare-switch", "Edit"},
        {"edit.compare-copy", "Edit"},
        {"transport.tap-tempo", "Transport"},
        {"view.groove-pool", "View"},
        {"edit.extract-groove", "Edit"},
        {"file.save-default-set", "File"},
        {"file.save-template", "File"},
        {"options.speak-menu-commands", "Options"},
        {"options.speak-slider-limits", "Options"},
        {"options.speak-time-in-seconds", "Options"},
        {"options.speak-info-text", "Options"},
        {"options.speak-parameter-states", "Options"},
        {"options.speak-extended-midi-note-description", "Options"},
        {"edit.group-notes-all", "Edit"},
        {"edit.group-notes-one", "Edit"},
        {"edit.ungroup-notes", "Edit"},
        {"options.midi-map", "Options"},
    });
    static_assert(table.size() == AppCommands::LastId - AppCommands::PlayStop + 1);
    const auto at = id - AppCommands::PlayStop;
    return at >= 0 && at < static_cast<int>(table.size()) ? &table[static_cast<std::size_t>(at)] : nullptr;
}
struct NamedKey {
    int code;
    const char *name;
};
const NamedKey kNamedKeys[] = {
    {juce::KeyPress::spaceKey, "Space"},       {juce::KeyPress::escapeKey, "Esc"},
    {juce::KeyPress::returnKey, "Return"},     {juce::KeyPress::tabKey, "Tab"},
    {juce::KeyPress::deleteKey, "Delete"},     {juce::KeyPress::backspaceKey, "Backspace"},
    {juce::KeyPress::insertKey, "Insert"},     {juce::KeyPress::upKey, "Up"},
    {juce::KeyPress::downKey, "Down"},         {juce::KeyPress::leftKey, "Left"},
    {juce::KeyPress::rightKey, "Right"},       {juce::KeyPress::pageUpKey, "PageUp"},
    {juce::KeyPress::pageDownKey, "PageDown"}, {juce::KeyPress::homeKey, "Home"},
    {juce::KeyPress::endKey, "End"},           {juce::KeyPress::F1Key, "F1"},
    {juce::KeyPress::F2Key, "F2"},             {juce::KeyPress::F3Key, "F3"},
    {juce::KeyPress::F4Key, "F4"},             {juce::KeyPress::F5Key, "F5"},
    {juce::KeyPress::F6Key, "F6"},             {juce::KeyPress::F7Key, "F7"},
    {juce::KeyPress::F8Key, "F8"},             {juce::KeyPress::F9Key, "F9"},
    {juce::KeyPress::F10Key, "F10"},           {juce::KeyPress::F11Key, "F11"},
    {juce::KeyPress::F12Key, "F12"},           {juce::KeyPress::numberPadAdd, "Num+"},
    {juce::KeyPress::numberPadSubtract, "Num-"}};
} // namespace
const char *AppCommands::stableId(int id) noexcept {
    const auto *e = stableEntry(id);
    return e != nullptr ? e->id : nullptr;
}
const char *AppCommands::category(int id) noexcept {
    const auto *e = stableEntry(id);
    return e != nullptr ? e->category : "ADI";
}
int AppCommands::commandFor(const std::string &stable) noexcept {
    for (int id = PlayStop; id <= LastId; ++id)
        if (const auto *e = stableEntry(id); e != nullptr && stable == e->id)
            return id;
    return 0;
}
std::string AppCommands::chordText(const juce::KeyPress &k) {
    std::string out;
    const auto mods = k.getModifiers();
    if (mods.isCommandDown())
        out += "Cmd+";
#if JUCE_MAC
    if ((mods.getRawFlags() & juce::ModifierKeys::ctrlModifier) != 0)
        out += "Ctrl+";
#endif
    if (mods.isAltDown())
        out += "Alt+";
    if (mods.isShiftDown())
        out += "Shift+";
    const int code = k.getKeyCode();
    for (const auto &n : kNamedKeys)
        if (n.code == code)
            return out + n.name;
    if (code > 32 && code < 127)
        return out + static_cast<char>(code >= 'a' && code <= 'z' ? code - 'a' + 'A' : code);
    return out + "#" + std::to_string(code);
}
std::optional<juce::KeyPress> AppCommands::parseChord(const std::string &text) {
    int mods = 0;
    std::string rest = text;
    const std::pair<const char *, int> prefixes[] = {{"Cmd+", juce::ModifierKeys::commandModifier},
                                                     {"Ctrl+", juce::ModifierKeys::ctrlModifier},
                                                     {"Alt+", juce::ModifierKeys::altModifier},
                                                     {"Shift+", juce::ModifierKeys::shiftModifier}};
    for (bool more = true; more;) {
        more = false;
        for (const auto &[prefix, flag] : prefixes) {
            const std::string p(prefix);
            if (rest.size() > p.size() && rest.compare(0, p.size(), p) == 0) {
                mods |= flag;
                rest = rest.substr(p.size());
                more = true;
            }
        }
    }
    for (const auto &n : kNamedKeys)
        if (rest == n.name)
            return juce::KeyPress(n.code, juce::ModifierKeys(mods), 0);
    if (rest.size() == 1 && rest[0] > 32 && rest[0] < 127) {
        const char ch = rest[0] >= 'A' && rest[0] <= 'Z' ? static_cast<char>(rest[0] - 'A' + 'a') : rest[0];
        return juce::KeyPress(ch, juce::ModifierKeys(mods), 0);
    }
    if (rest.size() > 1 && rest[0] == '#')
        return juce::KeyPress(std::atoi(rest.c_str() + 1), juce::ModifierKeys(mods), 0);
    return std::nullopt;
}
bool AppCommands::setInfoView(bool on, std::string &why) {
    if (!settings_.set("lookfeel.showInfoView", on, {}, why) || !settings_.save(why))
        return false;
    infoView_ = on;
    return true;
}
bool AppCommands::setBrowserPreviewEnabled(bool on, std::string &why) {
    if (!settings_.set(settings::kBrowserPreviewEnabledKey, on, {}, why) || !settings_.save(why))
        return false;
    browserPreviewEnabled_ = on;
    return true;
}
std::optional<float> AppCommands::keptZoom(const std::string &window, const std::string &display) const {
    const auto kept = settings::windowZoom(settings_, window, display);
    if (!kept)
        return std::nullopt;
    return static_cast<float>(*kept);
}
bool AppCommands::keepZoom(const std::string &window, const std::string &display, float zoom, std::string &why) {
    return settings::setWindowZoom(settings_, window, display, zoom, {}, why) && settings_.save(why);
}
bool AppCommands::setTabMovesFocus(bool on, std::string &why) {
    if (!settings_.set("lookfeel.tabMovesFocus", on, {}, why) || !settings_.save(why))
        return false;
    tabMovesFocus_ = on;
    return true;
}
bool AppCommands::setDelayCompensation(bool on, std::string &why) {
    if (!settings_.set("audio.delayCompensation", on, {}, why))
        return false;
    delayCompensation_ = on; // in force from here, as every Settings change is
    return settings_.save(why);
}
bool AppCommands::setEnvelopesLocked(bool locked, std::string &why) {
    if (!settings_.set("editing.automationFollowsClips", !locked, {}, why))
        return false;
    envelopesLocked_ = locked;
    const bool saved = settings_.save(why);
    manager.commandStatusChanged();
    if (onEnvelopeLockChanged)
        onEnvelopeLockChanged();
    return saved;
}
bool AppCommands::setChaseMidiNotes(bool on, std::string &why) {
    if (!settings_.set("midi.chaseNotes", on, {}, why))
        return false;
    chaseMidiNotes_ = on; // in force from here, as every Settings change is
    const bool saved = settings_.save(why);
    manager.commandStatusChanged();
    return saved;
}
bool AppCommands::setAutomationArmed(bool on, std::string &why) {
    if (!settings_.set(settings::kAutomationArmedKey, on, {}, why))
        return false;
    automationArmed_ = on;
    return settings_.save(why);
}
namespace {
const char *speechKey(int id) {
    switch (id) {
    case AppCommands::SpeakCommands: return "accessibility.menuCommands";
    case AppCommands::SpeakLimits: return "accessibility.sliderLimits";
    case AppCommands::SpeakSeconds: return "accessibility.seconds";
    case AppCommands::SpeakInfoText: return "accessibility.infoText";
    case AppCommands::SpeakParameterStates: return "accessibility.parameterStates";
    case AppCommands::SpeakExtendedMidiNotes: return "accessibility.extendedMidiNotes";
    default: return nullptr;
    }
}
} // namespace
bool AppCommands::speaks(int id) const {
    const auto *key = speechKey(id);
    return key && flag(settings_, key, false);
}
bool AppCommands::toggleSpeech(int id, std::string &why) {
    const auto *key = speechKey(id);
    if (!key || !settings_.set(key, !speaks(id), {}, why) || !settings_.save(why))
        return false;
    manager.commandStatusChanged();
    return true;
}
bool AppCommands::setWrapTabNavigation(bool on, std::string &why) {
    if (!settings_.set("lookfeel.wrapTabNavigation", on, {}, why) || !settings_.save(why))
        return false;
    wrapTab_ = on;
    return true;
}
namespace {
// The Note Editor's entry for a command of the window's menus, 0 when it has none. While the
// editor has the keyboard these commands act in it, as their keys do there: Delete on its notes,
// Duplicate on its notes or, with the loop brace selected, on the loop (manual 8.9), Split as its
// Chop or Split, the Time commands inside the clip (10.7.2).
int noteEditorItem(int id, const NoteEditor &notes) {
    using C = AppCommands;
    switch (id) {
    case C::Cut:
        return NoteEditor::kCut;
    case C::Copy:
        return NoteEditor::kCopy;
    case C::Paste:
        return NoteEditor::kPaste;
    case C::Duplicate:
        return notes.rulerSelection() == NoteEditor::RulerPart::Loop ? NoteEditor::kDuplicateLoop : NoteEditor::kDuplicate;
    case C::DeleteTrack:
        return NoteEditor::kDelete;
    case C::SelectAll:
        return NoteEditor::kSelectAll;
    case C::InvertSelection:
        return NoteEditor::kInvertSelection;
    case C::Quantize:
        return NoteEditor::kQuantize;
    case C::QuantizeSettings:
        return NoteEditor::kQuantizeSettings;
    case C::Split:
        return NoteEditor::kSplit;
    case C::CropClip:
        return NoteEditor::kCrop;
    case C::GroupNotesAll:
        return NoteEditor::kPlayAll;
    case C::GroupNotesOne:
        return NoteEditor::kPlayOne;
    case C::UngroupNotes:
        return NoteEditor::kUngroupNotes;
    case C::FitToTimeRange:
        return NoteEditor::kFitToRange;
    case C::DuplicateTime:
        return NoteEditor::kDuplicateTime;
    case C::DeleteTime:
        return NoteEditor::kDeleteTime;
    case C::InsertSilence:
        return NoteEditor::kInsertTime;
    default:
        return 0;
    }
}
// ED-04 / SC-185: Arrangement Crop Clip(s), including multi-clip selection and looped MIDI passes.
struct ArrangementCrop {
    std::int64_t clip = 0;
    std::optional<std::pair<std::int64_t, std::int64_t>> range;
    bool audio = false;
};
std::vector<ArrangementCrop> arrangementCrops(AdiRootComponent &root) {
    const auto &lanes = root.arrangement;
    const auto &geo = lanes.geometry;
    const auto &sel = geo.selection;
    if (!lanes.isVisible() || lanes.canvas.hasAutomationSelection() || root.editStore().readOnly())
        return {};
    const auto snapshot = root.current();
    if (!snapshot)
        return {};
    const auto canCrop = [](const engine::TrackNode &track, const engine::ClipNode &clip) {
        if (track.frozen || track.frozenByGroup != 0)
            return false;
        if (clip.audio)
            return track.kind == "audio";
        return isMidiTrack(track);
    };
    std::vector<ArrangementCrop> result;
    if (sel.clip != 0 || !sel.pickedClips.empty()) {
        const auto pickedIds = geo.selectedClips();
        for (const auto &track : snapshot->tracks) {
            for (const auto &clip : track->clips) {
                if (!geo.clipSelected(clip->id))
                    continue;
                if (!geo.shown(track->id) || !canCrop(*track, *clip))
                    return {};
                result.push_back({clip->id, std::nullopt, static_cast<bool>(clip->audio)});
            }
        }
        if (result.size() != pickedIds.size())
            return {};
        return result;
    }
    const auto [start, end] = std::minmax(sel.start, sel.end);
    if (end <= start)
        return {};
    const auto selectedTracks = geo.selectedTracks(lanes.reader());
    for (const auto &track : snapshot->tracks) {
        if (std::find(selectedTracks.begin(), selectedTracks.end(), track->id) == selectedTracks.end() ||
            !geo.shown(track->id))
            continue;
        for (const auto &clip : track->clips) {
            if (clip->laneId)
                continue;
            const auto from = std::max(start, clip->posTicks);
            const auto to = std::min(end, clip->posTicks + clip->lengthTicks);
            if (to <= from)
                continue;
            if (!canCrop(*track, *clip))
                return {};
            if (!clip->audio && clip->loopEnabled && clip->loopLengthTicks && *clip->loopLengthTicks > 0) {
                const auto srcFrom = clip->contentOffsetTicks + (from - clip->posTicks);
                const auto srcTo = clip->contentOffsetTicks + (to - clip->posTicks);
                if (srcTo > clip->loopStartTicks + *clip->loopLengthTicks && srcFrom < 0)
                    return {};
            }
            result.push_back({clip->id, std::pair{from, to}, static_cast<bool>(clip->audio)});
        }
    }
    return result;
}
} // namespace
void AppCommands::getAllCommands(juce::Array<juce::CommandID> &ids) {
    for (int id = PlayStop; id <= LastId; ++id)
        ids.add(id);
}
void AppCommands::getCommandInfo(juce::CommandID id, juce::ApplicationCommandInfo &info) {
    if (id < PlayStop || id > LastId) {
        info.setActive(false);
        return;
    }
    static constexpr const char *names[] = {"Play / stop",         "Stop",
                                  "Undo",                "Redo",
                                  "Flip Sides",          "Hide/Show Browser",
                                  "Arrangement Track Controls", "Hide/Show Device View",
                                  "Hide/Show Info View", "Zoom In Window",
                                  "Zoom Out Window",     "New Project",
                                  "Open Project...",     "Take Snapshot...",
                                  "Save Project As...",  "Settings...",
                                  "Zoom In",             "Zoom Out",
                                  "Zoom to Arrangement Time Selection",
                                  "Zoom Back",           "Optimize Arrangement Width",
                                  "Optimize Arrangement Height",
                                  "Move Insert Marker to Beginning",
                                  "Continue Play from Stop Point",
                                  "Insert Audio Track",  "Insert MIDI Track",
                                  "Delete Track",        "Rename",
                                  "Mixer",               "Channel EQ",
                                  "Quit",                "Control Bar",
                                  "Arrangement View",    "Device View",
                                  "Browser",             "Search in Browser",
                                  "Use Tab Key to Move Focus", "Follow",
                                  "Move Insert Marker to Playhead Position",
                                  "Increase Height of Selected Tracks",
                                  "Decrease Height of Selected Tracks",
                                  "Move Focus to Mixer", "Next Neighbor",
                                  "Previous Neighbor", "Full Screen",
                                  "Overview", "In/Out", "Narrow Grid", "Widen Grid",
                                  "Triplet Grid", "Snap to Grid", "Fixed Grid",
                                  "Wrap Tab Navigation", "Auto-zoom",
                                  "Group Tracks", "Ungroup Tracks", "Mix View", "Mix View in a Window",
                                  "Reference Track", "Play Reference", "Select All", "Insert Return Track",
                                  "Return Tracks", "Sends", "Mixer In/Out", "Solo Selected Tracks",
                                  "Deactivate Selected Track", "Activate/Deactivate Track 1",
                                  "Activate/Deactivate Track 2", "Activate/Deactivate Track 3",
                                  "Activate/Deactivate Track 4", "Activate/Deactivate Track 5",
                                  "Activate/Deactivate Track 6", "Activate/Deactivate Track 7",
                                  "Activate/Deactivate Track 8", "Mixer Sends",
                                  "Insert Time Signature Change", "Solo in Place",
                                  "Track Options", "Mixer Track Options", "Metronome", "Loop Selection",
                                  "Select Loop", "Add Locator", "Delete Locator", "Edit Info Text",
                                  "Undo History", "Save a Copy...", "Collect All and Save",
                                  "Collect and Export...", "Cut", "Copy", "Paste", "Duplicate",
                                  "Show Plug-In Windows", "Split", "Clip View",
                                  "Insert Empty MIDI Clip(s)", "Cut Time", "Copy Time", "Paste Time",
                                  "Duplicate Time", "Delete Time", "Insert Silence", "Create Fade In/Out",
                                  "Delete Fades/Crossfades", "Invert Selection", "Quantize", "Quantize Settings...",
                                  "Crop Clip", "Expand Clip View", "Fold to Notes", "Fold to Scale", "Highlight Scales",
                                  "Draw Mode", "Arrange Clip View Panels Automatically", "Arrange Clip View Panels Horizontally",
                                  "Arrange Clip View Panels Vertically", "Clip View", "Fit to Time Range",
                                  "Arrangement Record", "Export Audio/Video...", "Delay Compensation", "Solo Switches", "Cue Switches",
                                  "Live 12 Manual", "Keyboard Shortcuts", "Automation Mode", "Delete Automation",
                                  "Arm Selected Tracks", "Volume, Pan and Meters", "Switch Clip and Device Views",
                                  "Arrangement Record (Alternate Start)", "Computer MIDI Keyboard",
                                  "Import MIDI File...", "Export MIDI Clip...", "About ADI", "Import Audio File...",
                                  "Browser Preview", "Preview Selected", "Hot-Swap", "Manage Project Files...",
                                  "Toggle Favorite", "Toggle Red Collection",
                                  "Toggle Orange Collection", "Toggle Yellow Collection", "Toggle Green Collection",
                                  "Toggle Blue Collection", "Toggle Purple Collection", "Toggle Gray Collection",
                                  "Reverse Clip(s)", "Lock Envelopes", "Open Backup...", "Consolidate", "Audio Engine On/Off",
                                  "Browser Back", "Browser Forward",
                                  "Show or Hide Clip Volume Curve", "Previous Locator", "Next Locator", "Chase MIDI Notes", "Clip Panels", "Play Selection", "Show Take Lanes", "Insert Take Lane",
                                  "Performance Impact", "Freeze Track", "Bounce to New Track",
                                  "Compare: Switch Device State", "Compare: Copy Device State", "Tap Tempo",
                                  "Groove Pool", "Extract Groove",
                                  "Save Live Set As Default Set...", "Save Live Set As Template...",
                                  "Speak Menu Commands", "Speak Minimum and Maximum Sliders Values",
                                  "Speak Time in Seconds", "Speak Info Text", "Speak Parameter States",
                                  "Speak Extended MIDI Note Description",
                                  "Group Notes (Play All)", "Group Notes (Play One)", "Ungroup Notes", "Edit MIDI Map"};
    static_assert(std::size(names) == LastId - PlayStop + 1);
    info.setInfo(names[id - PlayStop], names[id - PlayStop], category(id), 0);
    if (id >= ToggleFavorite && id <= ToggleCollectionGray) {
        if (id != ToggleFavorite)
            info.addDefaultKeypress('1' + id - ToggleCollectionRed, 0);
        info.setActive(active_ && active_->browser.canMarkSelection());
        return;
    }
    if (id == TakeSnapshot && active_ && active_->needsFirstSave)
        info.setInfo("Save Project...", "Name this project", category(id), 0);
    if (id == Undo || id == Redo) {
        if (active_) {
            const auto [title, enabled] = active_->historyCommandInfo(id == Redo);
            info.setInfo(juce::String(title), names[id - PlayStop], category(id), 0);
            info.setActive(enabled);
        } else {
            info.setActive(false);
        }
    }
    const auto cmd = juce::ModifierKeys::commandModifier;
    const auto alt = juce::ModifierKeys::altModifier;
    const auto shift = juce::ModifierKeys::shiftModifier;
    // Live's Activate/Deactivate Track 1…8 (§42.19). The commands stay, for a user's own keys, but
    // with no default (WIN-01): the function keys do functions (ADR-0209 d9). F4 is the Mix View's;
    // F3 and F7 stay free, held for the Session View and offline processing.
    if (id >= ActivateTrack1 && id <= ActivateTrack8)
        info.setActive(active_ != nullptr);
    // Live 12 manual §41.1, §41.5, §41.9 and §41.20. Esc stops nothing: in Live
    // it closes a window or a dialog, and the window lane builds Live's keys.
    switch (id) {
    case PlayStop:
        info.addDefaultKeypress(juce::KeyPress::spaceKey, 0);
        break;
    case FreezeTrack: {
        using Action = AdiRootComponent::TrackRenderAction;
        const auto *track = active_ ? active_->reader().findTrack(active_->arrangement.geometry.selection.track) : nullptr;
        const auto action = track && track->frozen ? Action::Unfreeze : Action::Freeze;
        if (action == Action::Unfreeze)
            info.setInfo("Unfreeze Track", "Unfreeze Track", category(id), 0);
        info.addDefaultKeypress('f', cmd | alt | shift);
        info.setActive(track && active_->canRenderTrack(action, *track));
        break;
    }
    case ToggleGroovePool:
        info.addDefaultKeypress('6', cmd | alt);
        info.setActive(active_ && active_->grooves.available);
        info.setTicked(active_ && active_->grooves.isVisible());
        break;
    case ExtractGroove:
        info.setActive(active_ && active_->grooves.available && active_->arrangement.geometry.selection.clip != 0);
        break;
    case BounceToNewTrack:
        info.addDefaultKeypress('b', cmd);
        info.setActive(active_ && active_->renderSelection(true).has_value());
        break;
    case ConsolidateMidi:
        info.addDefaultKeypress('j', cmd);
        info.setActive(active_ != nullptr && (active_->renderSelection(false) || active_->canConsolidateMidi()));
        break;
    case BrowserBack:
        info.addDefaultKeypress('[', cmd);
        info.setActive(active_ != nullptr && active_->browser.canGoBack());
        break;
    case BrowserForward:
        info.addDefaultKeypress(']', cmd);
        info.setActive(active_ != nullptr && active_->browser.canGoForward());
        break;
    case PlaySelection: // Live 12 manual 42.20: stop playback at the end of the selection.
#if JUCE_MAC
        info.addDefaultKeypress(juce::KeyPress::spaceKey, alt);
#else
        info.addDefaultKeypress(juce::KeyPress::spaceKey, cmd);
#endif
        info.setActive(active_ != nullptr && active_->playbackSelection().has_value());
        break;
    case Undo:
        info.addDefaultKeypress('z', cmd);
        break;
    case Redo:
#if JUCE_MAC
        info.addDefaultKeypress('z', cmd | shift);
#else
        if (live_)
            info.addDefaultKeypress('y', cmd);
        else
            info.addDefaultKeypress('z', cmd | shift);
#endif
        break;
    case ToggleBrowser:
        info.addDefaultKeypress('b', cmd | alt);
        info.addDefaultKeypress('5', cmd | alt);
        break;
    case ToggleMixer:
        // The side panel of track controls; Ctrl/Cmd+Alt+M is the Mixer View's (§41.1).
        break;
    case ToggleMixerView:
        // Live 12: the View menu's Mixer and the toggle in the window's bottom-right
        // corner open the Mixer View in the Arrangement (manual 6.1, p. 162; §41.1).
        info.addDefaultKeypress('m', cmd | alt);
        info.setTicked(active_ != nullptr && active_->mixerView.isVisible());
        break;
    case ToggleClipView:
        // Live 12: the View menu's Clip View and the Clip View Selector at the window's foot
        // (manual 8; §41.1).
        info.addDefaultKeypress('3', cmd | alt);
        info.setTicked(active_ != nullptr && active_->clipView.isVisible());
        break;
    case ToggleDeviceView:
        info.addDefaultKeypress('4', cmd | alt);
        break;
    case AudioEngine:
        // SC-385: Live's Ctrl+Alt+Shift+E (Cmd+Alt+Shift+E): the audio engine off, freeing the interface for
        // another program or stopping a howl, and on again.
        info.addDefaultKeypress('e', cmd | alt | shift);
        break;
    case ToggleClipVolumeCurve:
        info.addDefaultKeypress('v', alt | shift);
        info.setActive(active_ != nullptr && active_->arrangement.isVisible() &&
                       active_->arrangement.canvas.canToggleSelectedClipVolumeCurve());
        break;
    case SwitchDetailView:
        info.addDefaultKeypress(juce::KeyPress::tabKey, shift);
        info.addDefaultKeypress(juce::KeyPress::F12Key, 0);
        info.setActive(active_ != nullptr && active_->arrangement.isVisible());
        break;
    case ToggleInfoView:
        // Shift+? : one platform reports the shifted character, the other the key.
        info.addDefaultKeypress('?', shift);
        info.addDefaultKeypress('/', shift);
        break;
    case ZoomIn:
        info.addDefaultKeypress('+', cmd);
        info.addDefaultKeypress('+', cmd | shift);
        info.addDefaultKeypress('=', cmd);
        break;
    case ZoomOut:
        info.addDefaultKeypress('-', cmd);
        break;
    // Ctrl/Cmd+S names an unnamed project once, then takes named snapshots
    // (ADR-0258 d3 and ADR-0203 d6, d12).
    case NewProject:
        info.addDefaultKeypress('n', cmd);
        break;
    case OpenProject:
        info.addDefaultKeypress('o', cmd);
        break;
    case TakeSnapshot:
        info.addDefaultKeypress('s', cmd);
        break;
    case SaveAs:
        info.addDefaultKeypress('s', cmd | shift);
        break;
    case Settings:
        info.addDefaultKeypress(',', cmd);
        break;
    // The arrangement: §6.2, §41.9, §41.16, §41.19, §41.20; ADR-0129's gate.
    case TimeZoomIn:
        info.addDefaultKeypress('+', 0);
        info.addDefaultKeypress('+', shift);
        info.addDefaultKeypress('=', 0);
        break;
    case TimeZoomOut:
        info.addDefaultKeypress('-', 0);
        break;
    case ZoomToSelection:
        info.addDefaultKeypress('z', 0);
        break;
    case ZoomBack:
        info.addDefaultKeypress('x', 0);
        break;
    case OptimizeWidth:
        info.addDefaultKeypress('w', 0);
        break;
    case OptimizeHeight:
        info.addDefaultKeypress('h', 0);
        break;
    case GoStart:
        info.addDefaultKeypress(juce::KeyPress::homeKey, 0);
        break;
    case ContinuePlay:
        info.addDefaultKeypress(juce::KeyPress::spaceKey, shift);
        break;
    case InsertAudioTrack:
        info.addDefaultKeypress('t', cmd);
        break;
    case InsertMidiTrack:
        info.addDefaultKeypress('t', cmd | shift);
        break;
    case ShowTakeLanes:
    case InsertTakeLane: {
        const bool show = id == ShowTakeLanes;
        if (show)
            info.addDefaultKeypress('u', cmd | alt);
        else
            info.addDefaultKeypress('t', shift | alt);
        const auto track = active_ ? active_->arrangement.geometry.selection.track : 0;
        const auto *target = active_ ? active_->reader().findTrack(track) : nullptr;
        const bool lanesShown = active_ && active_->arrangement.geometry.shownTakeLanes.contains(track) &&
                                !active_->arrangement.geometry.foldedTracks.contains(track);
        info.setActive(ArrangementView::supportsTakeLanes(target) &&
                       (show ? lanesShown || !target->takeLanes.empty() : !target->frozen));
        if (show)
            info.setTicked(lanesShown);
        break;
    }
    case InsertMidiClip:
        // Live 12's Create menu: Insert Empty MIDI Clip(s), on a time selection (§41.1).
        info.addDefaultKeypress('m', cmd | shift);
        break;
    case ImportAudioFile:
        info.setActive(active_ != nullptr && active_->chooseAudioFile);
        break;
    case DeleteTrack:
        info.addDefaultKeypress(juce::KeyPress::deleteKey, 0);
        info.addDefaultKeypress(juce::KeyPress::backspaceKey, 0);
        if (active_ != nullptr && active_->mixViewPanel.stack.hasDeviceContext()) {
            info.shortName = "Delete";
            info.setActive(true);
            break;
        }
        if (active_ != nullptr && active_->devices.focusedDevice()) {
            info.shortName = "Delete";
            info.setActive(true);
            break;
        }
        if (active_ == nullptr || !active_->arrangement.isVisible()) {
            info.setActive(false);
            break;
        }
        if (active_->arrangement.takeHeaderTarget) {
            info.shortName = "Delete Take Lane";
            info.setActive(active_->arrangement.canDeleteTakeHeader());
            break;
        }
        if (active_->arrangement.takeSelection) {
            info.shortName = "Delete";
            info.setActive(false);
            break;
        }
        if (active_->arrangement.canvas.hasAutomationSelection()) {
            const auto &selection = active_->arrangement.geometry.selection;
            const auto &canvas = active_->arrangement.canvas;
            if (selection.start != selection.end ||
                !(canvas.hasKeyboardFocus(true) && canvas.chosenAutomationPoint())) {
                info.shortName = "Delete Automation Range";
                info.setActive(selection.start != selection.end);
                break;
            }
        }
        // On a selected locator, Delete removes it (Live 12 manual 6.4).
        if (active_->arrangement.selectedLocator != 0) {
            info.shortName = "Delete Locator";
            info.setActive(true);
            break;
        }
        // On a selected time signature marker, Delete removes it (Live 12 manual 6.5).
        if (active_->arrangement.selectedMeter >= 0) {
            info.shortName = "Delete Time Signature Change";
            info.setActive(true);
            break;
        }
        {
            const auto &selection = active_->arrangement.geometry.selection;
            const auto &canvas = active_->arrangement.canvas;
            const bool detail = canvas.hasKeyboardFocus(true) && active_->automationMode() &&
                                canvas.chosenAutomationPoint().has_value();
            const bool material = detail || selection.clip != 0 || selection.start != selection.end;
            if (material)
                info.shortName = "Delete";
            info.setActive(material ||
                           (selection.track != 0 && !active_->arrangement.canvas.hasKeyboardFocus(true)));
        }
        break;
    case Quit:
        // §41.3: Ctrl+Q. On the Mac Cmd+Q is the application menu's own Quit, which
        // reaches the same place (systemRequestedQuit).
#if !JUCE_MAC
        info.addDefaultKeypress('q', cmd);
#endif
        break;
    case RenameTrack: // §41.5; on a selected time signature marker, Edit Time Signature (manual 6.5)
        info.addDefaultKeypress('r', cmd);
        if (active_ != nullptr && (active_->mixViewPanel.stack.hasDeviceContext() || active_->devices.focusedDevice())) {
            info.shortName = "Rename";
            info.setActive(true);
            break;
        }
        if (active_ != nullptr && active_->arrangement.isVisible() && active_->arrangement.selectedLocator != 0) {
            info.shortName = "Rename Locator";
            info.setActive(true);
            break;
        }
        if (active_ != nullptr && active_->arrangement.isVisible() && active_->arrangement.selectedMeter >= 0) {
            info.shortName = "Edit Time Signature";
            info.setActive(true);
            break;
        }
        info.setActive(active_ && active_->arrangement.isVisible() &&
                       (active_->arrangement.geometry.selection.track != 0 ||
                        active_->arrangement.geometry.selection.clip != 0));
        break;
    case InsertTimeSignatureChange: // manual 6.5: at the insert marker
        info.setActive(active_ != nullptr);
        break;
    case ToggleMixView:
        // ADR-0209 d9: F4 opens and closes the Mix View; the function keys do functions.
        info.addDefaultKeypress(juce::KeyPress::F4Key, 0);
        info.setTicked(active_ != nullptr && active_->state().mixView);
        break;
    case DetachMixView: // ADR-0209 d11: docked in the centre, or in a window onto any display
        info.setTicked(active_ != nullptr && active_->state().mixViewDetached);
        break;
    case ToggleReferenceTrack: { // ADR-0209 §4, d11: the reference track, hidden by default
        const bool assigned = active_ != nullptr && active_->referenceTrack() != 0;
        info.setActive(assigned);
        info.setTicked(assigned && active_->state().showReference);
        if (!assigned)
            info.description = AdiRootComponent::kNoReferenceTrack;
        break;
    }
    case PlayReference: // ADR-0209 d9: [REF] and Shift+R; Ctrl+R stays Rename
        info.addDefaultKeypress('r', shift);
        info.setActive(false);
        info.description = active_ != nullptr && active_->referenceTrack() != 0
            ? AdiRootComponent::kReferencePlaybackUnavailable : AdiRootComponent::kNoReferenceTrack;
        break;
    case InsertReturnTrack: // §18.4, §42.19: Ctrl/Cmd+Alt+T
        info.addDefaultKeypress('t', cmd | juce::ModifierKeys::altModifier);
        break;
    case ToggleReturnTracks: // §18.4, §42.1: Hide/Show Return Tracks, Ctrl/Cmd+Alt+R
        info.addDefaultKeypress('r', cmd | juce::ModifierKeys::altModifier);
        info.setTicked(active_ != nullptr && !active_->state().hideReturns);
        break;
    case ToggleSends: // The Sends shortcut acts on the open Mixer.
        info.addDefaultKeypress('s', cmd | juce::ModifierKeys::altModifier);
        info.setTicked(active_ != nullptr && active_->state().mixerView && active_->state().mixerSends);
        break;
    case ToggleTrackMixer:
        info.setTicked(active_ != nullptr && active_->state().trackMixer);
        break;
    case ToggleMixerInOut: // Live 12's Mixer Controls In/Out: the Mixer View's own; no key of its own
        info.setTicked(active_ != nullptr && active_->state().mixerInOut);
        break;
    case ToggleMixerSends: // Live 12's Mixer Controls > Sends
        info.setTicked(active_ != nullptr && active_->state().mixerSends);
        break;
    case ToggleTrackOptions: // Live's Track Options (manual 18.7): the track controls' Track Delay; no key
        info.setTicked(active_ != nullptr && active_->state().trackOptions);
        break;
    case TogglePerformanceImpact:
        info.setTicked(active_ != nullptr && active_->state().performanceImpact);
        break;
    case ToggleMixerTrackOptions: // Live 12's Mixer Controls Track Options: the Mixer View's own Track Delay
        info.setTicked(active_ != nullptr && active_->state().mixerTrackOptions);
        break;
    // Live's Edit menu (manual 41.5): Cut, Copy, Paste and Duplicate on Ctrl/Cmd+X, C, V and D.
    // They act on the device with the focus, Paste also at the chain's chosen end (manual 23.2.1);
    // else on the Arrangement's chosen clip or time selection (manual 6.9; E2).
    case Cut:
    case Copy:
    case Paste:
    case Duplicate: {
        info.addDefaultKeypress(id == Cut ? 'x' : id == Copy ? 'c' : id == Paste ? 'v' : 'd', cmd);
        // The Mix View's STACK takes them while a device there has the focus (it does them itself);
        // else the device chain, else the Arrangement.
        using Clip = DeviceChainStrip::Clip;
        const auto clip = id == Cut ? Clip::Cut : id == Copy ? Clip::Copy : id == Paste ? Clip::Paste : Clip::Duplicate;
        const bool stack = active_ && active_->mixViewPanel.stack.hasDeviceContext();
        const bool copied = active_ && active_->devices.holdsCopy && active_->devices.holdsCopy();
        bool stackDuplicate = true;
        if (stack && clip == Clip::Duplicate) {
            const auto target = active_->mixViewPanel.stack.model().focus().item;
            const auto feed = active_->devices.publication ? active_->devices.publication() : nullptr;
            if (const auto *d = feed ? publishedDevice(*feed, target.device) : nullptr;
                d && !d->plugin && mix::functionForUid(d->uid) != nullptr)
                stackDuplicate = false;
        }
        info.setActive(active_ && (stack ? (clip == Clip::Paste ? copied : clip == Clip::Duplicate ? stackDuplicate : true)
                                         : active_->canClipboard(static_cast<int>(id))));
        break;
    }
    case CreateFade: // manual 6.8: Create > Create Fade In/Out or Create Crossfade, Ctrl/Cmd+Alt+F
        info.addDefaultKeypress('f', cmd | alt);
        if (active_ != nullptr && active_->selectionCrossfades())
            info.shortName = "Create Crossfade";
        info.setActive(active_ != nullptr &&
                       active_->arrangement.geometry.selection.start != active_->arrangement.geometry.selection.end);
        break;
    case DeleteFades: // manual 6.8: Delete Fades/Crossfades, Ctrl/Cmd+Alt+Backspace
        info.addDefaultKeypress(juce::KeyPress::backspaceKey, cmd | alt);
        info.addDefaultKeypress(juce::KeyPress::deleteKey, cmd | alt);
        info.setActive(active_ != nullptr);
        break;
    // Live's …Time commands (manual 6.11, 41.5): Ctrl/Cmd+Shift with X, C, V, D and Delete; Insert
    // Silence on Ctrl/Cmd+I.
    case CutTime:
    case CopyTime:
    case PasteTime:
    case DuplicateTime:
        info.addDefaultKeypress(id == CutTime ? 'x' : id == CopyTime ? 'c' : id == PasteTime ? 'v' : 'd', cmd | shift);
        info.setActive(active_ != nullptr && active_->canTimeCommand(static_cast<int>(id)));
        break;
    case DeleteTime:
        info.addDefaultKeypress(juce::KeyPress::deleteKey, cmd | shift);
        info.addDefaultKeypress(juce::KeyPress::backspaceKey, cmd | shift);
        info.setActive(active_ != nullptr && active_->canTimeCommand(static_cast<int>(id)));
        break;
    case InsertSilence:
        info.addDefaultKeypress('i', cmd);
        info.setActive(active_ != nullptr && active_->canTimeCommand(static_cast<int>(id)));
        break;
    case Split: // manual 6.12, 41.5: Edit > Split, Ctrl/Cmd+E
        info.addDefaultKeypress('e', cmd);
        info.setActive(active_ != nullptr);
        break;
    case ReverseAudio:
        info.addDefaultKeypress('r', 0);
        info.setActive(active_ != nullptr && !active_->noteEditorHasContext() && active_->canReverseAudio());
        break;
    case TogglePluginWindows: // manual 23.3, 41.4: View > Show/Hide Plug-In Windows, Ctrl/Cmd+Alt+P
        info.addDefaultKeypress('p', cmd | alt);
        info.shortName = active_ != nullptr && active_->pluginWindowsShown() ? "Hide Plug-In Windows"
                                                                            : "Show Plug-In Windows";
        info.setActive(active_ != nullptr);
        break;
    case UndoHistory: // manual 5.4.2: View > Undo History, Ctrl/Cmd+Alt+Z
        info.addDefaultKeypress('z', cmd | alt);
        info.setActive(active_ != nullptr);
        break;
    case Metronome: // §42.20: Toggle Metronome, O; lit from the snapshot (#383)
        info.addDefaultKeypress('o', 0);
        info.setTicked(active_ != nullptr && active_->reader().transport().metronome);
        info.setActive(active_ != nullptr);
        break;
    case LoopSelection: // manual 6.6, §42.16: Ctrl/Cmd+L, the Edit menu's
        info.addDefaultKeypress('l', cmd);
        info.setActive(active_ != nullptr);
        break;
    case PreviousLocator: // Manual 6.4: users can map the locator controls to keys.
    case NextLocator:
        info.setActive(active_ != nullptr && active_->arrangement.isVisible());
        break;
    case AddLocator: // manual 6.4: the Create menu's and the scrub area's
        info.setActive(active_ != nullptr);
        break;
    case DeleteLocator: // manual 6.4: the Create menu's, on a selected locator
        info.setActive(active_ != nullptr && active_->arrangement.isVisible() && active_->arrangement.selectedLocator != 0);
        break;
    case EditInfoText:
        info.setActive(active_ && !active_->editStore().readOnly() &&
            ((active_->hasObjectInfo() && active_->devices.focusedDevice()) ||
             (active_->arrangement.isVisible() && (active_->arrangement.selectedLocator != 0 ||
              (active_->hasObjectInfo() && (active_->arrangement.geometry.selection.clip != 0 ||
                                            active_->arrangement.geometry.selection.track != 0))))));
        break;
    case SelectLoop: // §42.8: Select Material in Loop, Ctrl/Cmd+Shift+L; a click on the brace too
        info.addDefaultKeypress('l', cmd | shift);
        info.setActive(active_ != nullptr);
        break;
    case SoloSelected: // §42.19: Solo Selected Tracks, S
        info.addDefaultKeypress('s', 0);
        info.setActive(active_ != nullptr);
        break;
    case ArmSelected:
        info.addDefaultKeypress('c', 0);
        info.setActive(active_ != nullptr);
        break;
    case SoloInPlace: // manual 18.6: the Options menu's entry, ticked from the project's field (#412)
        info.setTicked(active_ != nullptr && active_->reader().soloInPlace());
        info.setActive(active_ != nullptr);
        break;
    case DeactivateSelected: // §42.19: Deactivate Selected Track, 0 (the Arrangement takes 0 for clips first)
        info.addDefaultKeypress('0', 0);
        info.setActive(active_ != nullptr);
        break;
    case AutomationMode: // manual 25.2, 41.7: A, the View menu's; the names bar's switch too
        info.addDefaultKeypress('a', 0);
        info.setTicked(active_ != nullptr && active_->automationMode());
        info.setActive(active_ != nullptr);
        break;
    case LockEnvelopes:
        info.setTicked(envelopesLocked());
        info.setActive(active_ != nullptr);
        break;
    case DeleteAutomation:
        info.addDefaultKeypress(juce::KeyPress::backspaceKey, cmd);
        info.addDefaultKeypress(juce::KeyPress::deleteKey, cmd);
        info.setActive(active_ != nullptr && active_->canDeleteShownAutomation());
        break;
    case ComputerMidiKeyboard:
        info.setInfo("Computer MIDI Keyboard", "Play MIDI notes from the computer keyboard.", "Options", 0);
        info.addDefaultKeypress('m', 0);
        info.setTicked(active_ != nullptr && active_->computerMidiEnabled());
        info.setActive(active_ != nullptr);
        break;
    case SelectAll: // §42.5: Ctrl/Cmd+A; a text field with the focus selects its own text first
        info.addDefaultKeypress('a', cmd);
        info.setActive(active_ != nullptr);
        break;
    case GroupTracks: // §41.5; manual 18.3
    case UngroupTracks: {
        info.addDefaultKeypress('g', id == GroupTracks ? cmd : cmd | shift);
        const auto snapshot = active_ != nullptr ? active_->current() : nullptr;
        const auto track = active_ != nullptr ? active_->arrangement.geometry.selection.track : 0;
        info.setActive(snapshot != nullptr && active_->trackGroupingContext() &&
                       (id == GroupTracks ? canGroup(snapshot->tracks, track) : canUngroup(snapshot->tracks, track)));
        break;
    }
    // Live 12's Navigate menu (online manual §41.4.1, §42.2): Alt, or Option, and the view's
    // number moves the keyboard focus there.
    case FocusControlBar:
        info.addDefaultKeypress('0', alt);
        break;
    case FocusArrangement:
        info.addDefaultKeypress('2', alt);
        break;
    case FocusClipView: // §41.2: the Clip View's editor
        info.addDefaultKeypress('3', alt);
        break;
    case FocusClipPanels: // §42.2: both panel shortcuts reach ADI's shared clip properties
        info.addDefaultKeypress('8', alt);
        info.addDefaultKeypress('p', alt | shift);
        break;
    case FocusDeviceView:
        info.addDefaultKeypress('4', alt);
        break;
    case FocusBrowser:
        info.addDefaultKeypress('5', alt);
        break;
    case SearchBrowser: // §41.4.1.6, §42.22
        info.addDefaultKeypress('f', cmd);
        break;
    case ToggleBrowserPreview:
        info.setTicked(browserPreviewEnabled_);
        break;
    case PreviewSelected:
        info.addDefaultKeypress(juce::KeyPress::returnKey, shift);
        info.addDefaultKeypress(juce::KeyPress::rightKey, 0);
        info.setActive(active_ && active_->browser.selectedSample() && active_->playSamplePreview);
        break;
    case CompareSwitch:
    case CompareCopy: {
        const auto *target = active_ ? active_->devices.comparisonTarget() : nullptr;
        const auto action = id == CompareSwitch ? DeviceCompare::Switch : DeviceCompare::Copy;
        const auto *label = DeviceChainStrip::compareLabel(target && target->bankB, action);
        info.setInfo(label, names[id - PlayStop], category(id), 0);
        if (id == CompareSwitch) info.addDefaultKeypress('p', 0);
        info.setActive(target != nullptr);
        break;
    }
    case HotSwap:
        info.addDefaultKeypress('q', 0);
        info.setActive(active_ && active_->devices.hasHotSwapContext());
        break;
    case TabMovesFocus: // §41.1.1: the Navigate menu's switch, also in the Settings
        info.setTicked(tabMovesFocus_);
        break;
    case WrapTabNavigation: // §41.1.1: the Navigate menu's too, and Display & Input's
        info.setTicked(wrapTab_);
        break;
    case AutoZoom: // Bitwig 6's Auto-zoom: the button over the track names and the View menu
        info.addDefaultKeypress('z', shift);
        info.setTicked(active_ != nullptr && active_->state().autoZoom);
        break;
    case Follow:
        info.addDefaultKeypress('f', alt | shift);
        info.setTicked(active_ != nullptr && active_->state().follow);
        break;
    // §42.16's Arrangement View keys that need no op.
    case InsertMarkerToPlayhead:
        info.addDefaultKeypress(juce::KeyPress::spaceKey, cmd | shift);
        break;
    case GrowTracks:
        info.addDefaultKeypress('+', alt);
        info.addDefaultKeypress('+', alt | shift);
        info.addDefaultKeypress('=', alt);
        break;
    case ShrinkTracks:
        info.addDefaultKeypress('-', alt);
        break;
    case FocusMixer: // §42.16
        info.addDefaultKeypress('m', alt | shift);
        break;
    // §41.4.1.2: Ctrl+Tab and Ctrl+Shift+Tab, Option on the Mac.
    case NextNeighbor:
#if JUCE_MAC
        info.addDefaultKeypress(juce::KeyPress::tabKey, alt);
#else
        info.addDefaultKeypress(juce::KeyPress::tabKey, cmd);
#endif
        break;
    case PreviousNeighbor:
#if JUCE_MAC
        info.addDefaultKeypress(juce::KeyPress::tabKey, alt | shift);
#else
        info.addDefaultKeypress(juce::KeyPress::tabKey, cmd | shift);
#endif
        break;
    // The View menu's toggles (§42.1).
    case FullScreen:
#if JUCE_MAC
        info.addDefaultKeypress('f', juce::ModifierKeys::ctrlModifier | cmd);
#else
        info.addDefaultKeypress(juce::KeyPress::F11Key, 0);
#endif
        info.setTicked(active_ != nullptr && active_->fullScreen());
        break;
    case ToggleOverview:
        info.addDefaultKeypress('o', cmd | alt);
        info.setTicked(active_ != nullptr && active_->arrangement.overview.isVisible());
        break;
    case ToggleInOut:
        info.addDefaultKeypress('i', cmd | alt);
        info.setTicked(active_ != nullptr && active_->state().inOut);
        break;
    // The editing grid (§6.10, §42.13), the Options menu's and the lanes' menu's.
    case NarrowGrid:
        info.addDefaultKeypress('1', cmd);
        break;
    case WidenGrid:
        info.addDefaultKeypress('2', cmd);
        break;
    case TripletGrid:
        info.addDefaultKeypress('3', cmd);
        info.setActive(active_ != nullptr && active_->arrangement.geometry.tripletsAvailable());
        info.setTicked(active_ != nullptr && active_->arrangement.geometry.tripletsActive());
        break;
    case SnapToGrid:
        info.addDefaultKeypress('4', cmd);
        info.setTicked(active_ != nullptr && active_->arrangement.geometry.grid.snap);
        break;
    case FixedGrid:
        info.addDefaultKeypress('5', cmd);
        info.setTicked(active_ != nullptr && active_->arrangement.geometry.grid.fixed);
        break;
    // The Note Editor's own (manual 10.5.2, 10.5.8, 10.7.1): Invert Selection on Ctrl/Cmd+Shift+A,
    // Quantize on Ctrl/Cmd+U and its settings on Ctrl/Cmd+Shift+U, Crop Clip on Ctrl/Cmd+Shift+J.
    // The editor supplies the note context below. Quantize and Crop also work in the Arrangement.
    case InvertSelection:
        info.addDefaultKeypress('a', cmd | shift);
        info.setActive(false);
        break;
    case Quantize:
    case QuantizeSettings: {
        info.addDefaultKeypress('u', id == Quantize ? cmd : cmd | shift);
        const bool sampleContext = active_ && active_->state().clipView && active_->clipView.audio() &&
                                   active_->clipView.sample.hasKeyboardFocus(true);
        const bool enabled = active_ && (id == Quantize && sampleContext ? active_->clipView.sample.canQuantize()
                                                                        : active_->canQuantizeArrangement());
        info.setActive(enabled);
        if (!enabled)
            info.description = sampleContext && id == Quantize ? "Warp the audio clip before quantizing it."
                                                               : "Select a MIDI clip or its notes to use Quantize.";
        break;
    }
    case CropClip: {
        info.addDefaultKeypress('j', cmd | shift);
        const auto targets = active_ ? arrangementCrops(*active_) : std::vector<ArrangementCrop>{};
        if (targets.size() > 1)
            info.setInfo("Crop Clip(s)", "Crop Clip(s)", category(id), 0);
        info.setActive(!targets.empty());
        break;
    }
    case GroupNotesAll:
    case GroupNotesOne:
    case UngroupNotes:
        info.setActive(false);
        break;
    case FitToTimeRange: // manual 10.5.5: the editor's, in the Edit menu too
        info.addDefaultKeypress('j', cmd | alt);
        info.setActive(false);
        break;
    case ArrangementRecord:
    case ArrangementRecordAlternate:
        info.addDefaultKeypress(juce::KeyPress::F9Key, id == ArrangementRecordAlternate ? shift : 0);
        info.setTicked(active_ != nullptr && active_->arrangementRecordEnabled());
        break;
    case DelayCompensation: // manual 18.7: the Options menu's switch, ticked from the setting (MX-04)
        info.setTicked(delayCompensation_);
        break;
    case SpeakInfoText:
        info.addDefaultKeypress('h', cmd | alt | shift);
        [[fallthrough]];
    case SpeakCommands:
    case SpeakLimits:
    case SpeakSeconds:
    case SpeakParameterStates:
    case SpeakExtendedMidiNotes:
        info.setTicked(speaks(id));
        break;
    case MidiMap:
        info.setTicked(active_ && active_->midiMapMode());
        info.setActive(active_ != nullptr);
        info.addDefaultKeypress('m', cmd);
        break;
    case ChaseMidiNotes: // SC-232: the Options menu's switch, ticked from `midi.chaseNotes`
        info.setTicked(chaseMidiNotes_);
        break;
    case SoloSwitches: // manual 18.6: the Options menu's pair, one ticked, from the project's field
    case CueSwitches:
        info.setTicked(active_ != nullptr && active_->current() &&
                       active_->current()->cue.cueMode == (id == CueSwitches));
        info.setActive(active_ != nullptr && active_->current() && active_->cueSwitchesAvailable());
        break;
    case ImportMidiFile:
        info.setActive(active_ != nullptr && active_->current() != nullptr);
        break;
    case ExportMidiClip:
        info.addDefaultKeypress('e', cmd | shift);
        info.setActive(active_ != nullptr && active_->midiClipForExport() != 0);
        break;
    case ExportAudio: // manual 5.2.1 and §41.3: Ctrl/Cmd+Shift+R
        info.addDefaultKeypress('r', cmd | shift);
        break;
    case ExpandClipView: // manual 10.2; Live 12's View menu: Expand Clip View, Ctrl/Cmd+Alt+E
        info.addDefaultKeypress('e', cmd | alt);
        info.setTicked(active_ != nullptr && active_->clipViewFull());
        info.setActive(active_ != nullptr && active_->clipView.isVisible());
        break;
    case ArrangePanelsAutomatically: // manual 8.1.2: the View menu's three, one of them ticked
    case ArrangePanelsHorizontally:
    case ArrangePanelsVertically:
        info.setTicked(active_ != nullptr && static_cast<int>(active_->clipView.arrangement()) == id - ArrangePanelsAutomatically);
        info.setActive(active_ != nullptr && active_->clipView.isVisible());
        break;
    case DrawMode:
        info.addDefaultKeypress('b', 0);
        info.setActive(active_ != nullptr);
        info.setTicked(active_ != nullptr && active_->drawMode());
        break;
    // The editor's switches (manual 10.4.1, 10.6): F, G and K are the editor's own keys.
    // From a menu they are thrown whenever the editor is on screen.
    case FoldToNotes:
    case FoldToScale:
    case HighlightScales: {
        info.addDefaultKeypress(id == FoldToNotes ? 'f' : id == FoldToScale ? 'g' : 'k', 0);
        const bool shown = active_ != nullptr && active_->noteEditorShown();
        info.setActive(shown);
        if (!shown)
            break;
        const auto &notes = active_->clipView.notes;
        const auto entry = notes.contextEntry(id == FoldToNotes   ? NoteEditor::kFoldToNotes
                                              : id == FoldToScale ? NoteEditor::kFoldToScale
                                                                  : NoteEditor::kHighlightScale);
        info.setActive(entry.enabled);
        info.setTicked(entry.ticked);
        break;
    }
    default:
        break;
    }
    // While the Note Editor has the keyboard, the Edit and Options menus' commands are its own
    // (manual 10.5 and on): each reads as the editor's entry does and is greyed when the editor
    // has nothing for it to act on. The Mix View's STACK, with a device in focus, comes first.
    if (active_ != nullptr && active_->noteEditorHasContext() && !active_->mixViewPanel.stack.hasDeviceContext()) {
        const auto &notes = active_->clipView.notes;
        if (const int item = noteEditorItem(id, notes); item != 0) {
            const auto entry = notes.contextEntry(item);
            info.shortName = entry.text;
            info.setActive(entry.enabled);
            info.setTicked(entry.ticked);
        } else if (id == CutTime || id == CopyTime || id == PasteTime) {
            info.setActive(false); // the editor has Duplicate, Delete and Insert Time (manual 10.7.2)
        } else if (id == RenameTrack) {
            info.shortName = "Rename";
            info.setActive(true);
        } else if (id == TripletGrid) {
            info.setActive(true);
            info.setTicked(notes.time.grid.triplet);
        } else if (id == SnapToGrid) {
            info.setTicked(notes.time.grid.snap);
        } else if (id == FixedGrid) {
            info.setTicked(notes.time.grid.fixed);
        }
    }
    // SC-682 / SC-698 / SC-226: while the Sample Editor or Clip Envelope Editor has the keyboard,
    // Edit > Delete acts only on its chosen Warp marker or breakpoint and is disabled when none is chosen.
    if (active_ != nullptr && active_->clipView.isVisible() && !active_->mixViewPanel.stack.hasDeviceContext() &&
        id == DeleteTrack) {
        if (active_->clipView.audio()) {
            if (active_->clipView.sample.hasKeyboardFocus(true)) {
                info.shortName = "Delete";
                info.setActive(active_->clipView.sample.hasSelectedWarpMarker());
            } else if (active_->clipView.envelopesShown() && active_->clipView.audioEnvelopes.hasKeyboardFocus(true)) {
                info.shortName = "Delete";
                info.setActive(active_->clipView.audioEnvelopes.hasSelectedBreakpoint());
            }
        } else if (active_->clipView.midi() && active_->clipView.envelopesShown() &&
                   active_->clipView.envelopes.hasKeyboardFocus(true)) {
            info.shortName = "Delete";
            info.setActive(active_->clipView.envelopes.hasSelectedBreakpoint());
        }
    }
    // SC-681: while the Browser or the Undo History has the keyboard, Edit > Delete from the menu
    // never acts on the song's selection. In the Browser it removes the chosen tuning (SC-241).
    if (active_ != nullptr && id == DeleteTrack &&
        ((active_->browser.isShowing() && active_->browser.hasKeyboardFocus(true)) ||
         (active_->undoHistory.isShowing() && active_->undoHistory.hasKeyboardFocus(true)))) {
        info.shortName = "Delete";
        info.setActive(active_->browser.isShowing() && active_->browser.hasKeyboardFocus(true) &&
                       active_->browser.tuningSelected());
    }
    if (active_ && id == DeleteTrack && active_->grooves.isShowing() && active_->grooves.hasKeyboardFocus(true)) {
        info.shortName = "Delete";
        info.setActive(active_->grooves.tableSelected());
    }
    if (active_ && id == DeleteTrack && (midiToolsFocused(active_->clipView) || toolWindowFocused(*active_))) {
        info.shortName = "Delete";
        info.setActive(false);
    }
    if (active_ && (active_->mixViewPanel.stack.hasToolbarFocus() || active_->mixViewPanel.hasAnalyzerControlFocus() ||
                    active_->mixViewPanel.hasChannelControlFocus() || active_->mixViewPanel.hasFocusPageControlFocus()) &&
        deviceOrTrackEditCommand(id))
        info.setActive(false);
    if (active_ && newerProjectEdit(*active_, id)) {
        info.setActive(false);
        info.description = kNewerProjectReason;
    }
    if (active_ && id == DeleteTrack && textInputFocused(*active_)) {
        info.shortName = "Delete";
        info.setActive(false);
    }
    if (active_ && (!active_->isEnabled() || blocksSongClipboard(*active_, id)))
        info.setActive(false);
}
bool AppCommands::key(const juce::KeyPress &pressed, AdiRootComponent &root, bool allowComputerMidi) {
    if (!root.isEnabled())
        return true;
    activate(root);
    const bool typing = textInputFocused(root);
    const auto *mappings = manager.getKeyMappings();
    if (root.browser.list.hasKeyboardFocus(true)) {
        auto direct = mappings->findCommandForKeyPress(pressed);
        if (direct == 0 && isShiftedDigitKey(pressed))
            direct = mappings->findCommandForKeyPress(stripShiftForDigit(pressed));
        if (direct >= ToggleFavorite && direct <= ToggleCollectionGray)
            return root.command(direct);
    }
    if (root.arrangement.canvas.hasKeyboardFocus(false) && root.arrangement.canvas.automationShortcut(pressed))
        return true;
    if (allowComputerMidi && root.playComputerMidiKey(pressed))
        return true;
    auto key = allowComputerMidi ? root.computerMidiShortcut(pressed) : pressed;
    auto id = mappings->findCommandForKeyPress(key);
    if (id == 0) {
        const auto latin = nonLatinShortcutFallback(key);
        if (latin != key) {
            if (const auto mapped = mappings->findCommandForKeyPress(latin); mapped != 0) {
                key = latin;
                id = mapped;
            }
        }
    }
    if (id == 0 && isShiftedDigitKey(key)) {
        const auto unshifted = stripShiftForDigit(key);
        if (const auto mapped = mappings->findCommandForKeyPress(unshifted); mapped != 0) {
            key = unshifted;
            id = mapped;
        }
    }
    const int physical = computerMidiKeyCode(pressed);
    if (allowComputerMidi && id == 0 && (physical == 'm' || physical == 'M') &&
        mappings->findCommandForKeyPress(juce::KeyPress('m', pressed.getModifiers(), 0)) == ComputerMidiKeyboard)
        id = ComputerMidiKeyboard;
    if (id == ComputerMidiKeyboard)
        return allowComputerMidi && root.pressComputerMidiToggle(computerMidiToggleKey(physical, pressed.getKeyCode()));
    if (typing && id != 0 && blocksKeyWhileTyping(id))
        return false;
    // SC-368: a user-assigned key taps once per press, even if the keyboard repeats.
    if (id == TapTempo) {
        if (root.tapKey_ == pressed.getKeyCode() && shortcutKeyDown(root.input, pressed.getKeyCode()))
            return true;
        root.tapKey_ = pressed.getKeyCode();
    }
    if (id == PreviewSelected)
        return root.browser.list.hasKeyboardFocus(true) && root.browser.previewKey(key);
    if (id == Quantize || id == QuantizeSettings) {
        if (!root.noteEditorHasContext() && !root.canQuantizeArrangement())
            return root.command(id);
    }
    if ((id == CompareSwitch || id == CompareCopy) &&
        (!root.devices.comparisonTarget() || (root.transport.keyboard.getToggleState() && pressed == juce::KeyPress('p'))))
        return false;
    if (id == HotSwap && (!root.devices.hasHotSwapContext() ||
                         (root.transport.keyboard.getToggleState() && pressed == juce::KeyPress('q'))))
        return false;
    if (id >= ToggleFavorite && id <= ToggleCollectionGray)
        return false;
    if ((id == Undo || id == Redo) && root.recordingHoldsHistory()) {
        // JUCE skips inactive commands. A mapped Undo or Redo key can still say why it is held.
        root.command(id);
        return true;
    }
    if (id == ShowTakeLanes)
        return root.command(id); // The mapped key can explain why an empty track has nothing to show.
    if (id == SwitchDetailView && tabMovesFocus_ &&
        key == juce::KeyPress(juce::KeyPress::tabKey, juce::ModifierKeys::shiftModifier, 0))
        return false;
    // Fold to Notes, Fold to Scale and Highlight Scales only act on keys while the Note Editor
    // has context; outside it, their keys do not fold or highlight notes.
    if (id >= FoldToNotes && id <= HighlightScales && !root.noteEditorHasContext())
        return false;
    if ((id == GroupTracks || id == UngroupTracks) && !root.trackGroupingContext())
        return false;
    if (id == DrawMode || id == ArmSelected) {
        if (root.transport.keyboard.getToggleState() &&
            nonLatinShortcutFallback(pressed) == juce::KeyPress(id == DrawMode ? 'b' : 'c'))
            return false;
    }
    // A with the Note Editor's keyboard stays the editor's: Automation Mode is the Arrangement's.
    if (id == AutomationMode && root.clipView.notes.hasContext())
        return false;
    // A latching key runs its command once while it is held (Live 42.25): the root times it. One let
    // go where the window could not see it (the focus elsewhere) goes down anew, and nothing goes back.
    if (AdiRootComponent::latches(id)) {
        if (root.latch().held() && !shortcutKeyDown(root.input, root.latch().key()))
            root.letGoUnseen();
        return root.latchKey(id, pressed.getKeyCode(), true, root.input.ms());
    }
    return manager.getKeyMappings()->keyPressed(key, &root);
}
void AppCommands::activate(AdiRootComponent &root) {
    if (active_ == &root)
        return; // Rebuilding a native menu already queries this root's command state.
    active_ = &root;
    if (auto *tools = root.clipView.midiTools())
        tools->activate();
    manager.commandStatusChanged();
}
void AppCommands::detach(AdiRootComponent &root) {
    if (active_ == &root)
        active_ = nullptr;
}
bool AppCommands::perform(const InvocationInfo &info) {
    // A command the root refuses has still been handled: the Status Bar says why.
    if (active_ == nullptr)
        return false;
    auto id = info.commandID;
    if (info.invocationMethod == InvocationInfo::fromKeyPress) {
        // SC-787: a tool has already declined this key. An explicit menu choice is separate.
        if (arrangementEditKey(id)) {
            const auto focused = [](const juce::Component &c) { return c.isShowing() && c.hasKeyboardFocus(true); };
            const auto &clip = active_->clipView;
            const auto &mix = active_->mixViewPanel;
            if (focused(active_->browser) || focused(active_->undoHistory) || focused(active_->grooves) ||
                midiToolsFocused(clip) || focused(clip.sample) || focused(clip.envelopes) || focused(clip.audioEnvelopes) ||
                mix.hasChannelControlFocus() || mix.hasAnalyzerControlFocus() || mix.hasFocusPageControlFocus() ||
                mix.stack.hasToolbarFocus() ||
                (id != RenameTrack && mix.stack.hasDeviceContext()))
                return true;
        }
        if ((id == ToggleSends || id == ToggleMixerSends) && !active_->state().mixerView)
            return true;
        if (id == ToggleInOut && active_->state().mixerView)
            id = ToggleMixerInOut;
    }
    if (speaks(SpeakCommands)) {
        juce::ApplicationCommandInfo action(id);
        getCommandInfo(id, action);
        active_->announce(action.shortName);
    }
    active_->command(id);
    return true;
}
StatusBar::StatusBar(AdiRootComponent &root) : root_(root) {
    // Live's corners: the Info View's toggle on the left, the Detail View's on the right.
    for (juce::TextButton *b : std::initializer_list<juce::TextButton *>{&infoToggle, &detailToggle}) {
        addAndMakeVisible(*b);
        b->setColour(juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
        b->getProperties().set(controls::iconTooltip, true);
    }
    infoToggle.setTitle("Info View");
    infoToggle.setTooltip("Shows or hides the Info View. Shift+?.");
    infoToggle.onClick = [this] { root_.command(AppCommands::ToggleInfoView); };
    detailToggle.setTitle("Detail View");
    detailToggle.setTooltip("Shows or hides the Device View. Ctrl/Cmd+Alt+4. Alt-click shows both views.");
    addAndMakeVisible(clipToggle);
    clipToggle.setColour(juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
    clipToggle.setColour(juce::TextButton::buttonOnColourId, juce::Colours::transparentBlack);
    clipToggle.setTitle("Clip View");
    clipToggle.setTooltip("Shows or hides the Clip View. Ctrl/Cmd+Alt+3. Alt-click shows both views.");
    clipToggle.setClickingTogglesState(false);
    clipToggle.addMouseListener(this, false);
    addAndMakeVisible(mixerToggle);
    mixerToggle.setTitle("Mixer View");
    mixerToggle.setTooltip("Shows or hides the Mixer. Ctrl/Cmd+Alt+M.");
    mixerToggle.setClickingTogglesState(false);
    mixerToggle.onClick = [this] { root_.command(AppCommands::ToggleMixerView); };
    addAndMakeVisible(mixerOptions);
    mixerOptions.setTitle("Mixer View options");
    mixerOptions.setTooltip("Shows or hides the Mixer's In/Out, Sends and Return Tracks.");
    mixerOptions.setColour(juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
    mixerOptions.onClick = [this] {
        root_.mixerOptionsMenu().showMenuAsync(juce::PopupMenu::Options{}.withTargetComponent(&mixerOptions));
    };
    addChildComponent(audioSettings);
    audioSettings.setTitle("Audio Settings");
    audioSettings.onClick = [this] {
        if (root_.openAudioSettings)
            root_.openAudioSettings();
    };
    addChildComponent(playbackIssues);
    playbackIssues.setColour(juce::TextButton::textColourOffId, look::error);
    playbackIssues.setTooltip("Shows what cannot play in this project.");
    playbackIssues.onClick = [this] {
        if (playbackProblems_.empty())
            return;
        if (onPlaybackProblems)
            onPlaybackProblems(playbackProblemMessages());
        else
            root_.showPlaybackProblems();
    };
    addChildComponent(showExportedFile);
    showExportedFile.setTitle("Show in Browser");
    showExportedFile.onClick = [this] {
        if (exportedFile_.empty())
            return;
        const juce::File file(juce::String::fromUTF8(media::pathUtf8(exportedFile_).c_str()));
        if (!file.existsAsFile()) {
            finishExport("The exported file is no longer on disk.");
            return;
        }
        if (revealExportedFile)
            revealExportedFile(exportedFile_);
        else
            root_.showInBrowser(exportedFile_);
    };
    addChildComponent(cancelTrackRender);
    cancelTrackRender.setTitle("Cancel Track Render");
}
void StatusBar::setAudioDeviceProblem(juce::String problem) {
    audioDeviceProblem_ = std::move(problem);
    audioSettings.setVisible(audioDeviceProblem_.isNotEmpty());
    audioSettings.setTooltip(audioDeviceProblem_);
    resized();
    repaint();
}
std::vector<std::string> StatusBar::playbackProblemMessages() const {
    // Keep the engine reasons intact for comparisons and item markers.
    auto messages = playbackProblems_;
    constexpr std::string_view tag = ": kept as a placeholder (ADR-0011): ";
    for (auto &message : messages) {
        const std::string_view text = message;
        const auto pos = text.rfind(tag);
        if (!text.starts_with("devices#") || pos == text.npos || !missingFromPluginScan(text.substr(pos + tag.size())))
            continue;
        const auto label = text.substr(0, pos);
        const auto name = label.find(" (");
        std::string plugin = "Plug-in";
        if (name != label.npos && label.ends_with(')'))
            plugin = label.substr(name + 2, label.size() - name - 3);
        else
            plugin += " " + std::string(label.substr(std::string_view("devices").size()));
        message = plugin + " not found. " + kRescanPlugin;
    }
    return messages;
}
bool StatusBar::setPlaybackProblems(const std::vector<std::string> &problems) {
    if (playbackProblems_ == problems)
        return false;
    auto projected = projectPlaybackProblems(problems);
    playbackProblems_ = std::move(projected.reasons);
    root_.arrangement.canvas.setPlaybackProblemIds(std::move(projected.clipIds));
    root_.devices.setPlaybackProblemIds(std::move(projected.deviceIds));
    root_.mixViewPanel.repaint();
    root_.refreshPlaybackProblemList();
    playbackIssues.setVisible(!problems.empty());
    playbackIssueLabel_ = juce::String(problems.size()) + (problems.size() == 1 ? " playback issue" : " playback issues");
    playbackIssues.setTitle(playbackIssueLabel_);
    resized();
    repaint();
    return true;
}
void StatusBar::setMissingCueOutput(std::optional<int> firstChannel, bool mono) {
    if (firstChannel == missingCueOutput_ && mono == missingCueMono_)
        return;
    missingCueOutput_ = firstChannel;
    missingCueMono_ = mono;
    cueOutputProblem_.clear();
    if (firstChannel) {
        cueOutputProblem_ = "Cue Out " + juce::String(*firstChannel + 1);
        if (!mono) cueOutputProblem_ += "/" + juce::String(*firstChannel + 2);
        cueOutputProblem_ += " unavailable. Metronome and sample preview are silent.";
    }
    setTooltip(cueOutputProblem_);
    repaint();
}
void StatusBar::showZoom(float zoom) {
    zoomReadout_ = "Zoom: " + juce::String(juce::roundToInt(zoom * 100.f)) + "%";
    zoomReadoutUntil_ = root_.input.ms() + 1500;
    repaint();
}
void StatusBar::expireZoom() {
    if (zoomReadout_.isNotEmpty() && root_.input.ms() >= zoomReadoutUntil_) {
        zoomReadout_.clear();
        repaint();
    }
}
juce::String StatusBar::messageText() const {
    if (canShowDropFeedback()) {
        const auto drop = root_.arrangement.canvas.dropStatusText();
        if (drop.isNotEmpty()) return drop;
    }
    auto text = audioDeviceProblem_;
    if (!root_.error().empty()) {
        if (text.isNotEmpty())
            text << "  ";
        text << juce::String(root_.error());
    }
    if (cueOutputProblem_.isNotEmpty()) {
        if (text.isNotEmpty())
            text << "  ";
        text << cueOutputProblem_;
    }
    if (text.isNotEmpty()) return text;
    if (zoomReadout_.isNotEmpty()) return zoomReadout_;
    if (root_.mixerStatusText_.isNotEmpty()) return root_.mixerStatusText_;
    if (const auto device = root_.devices.selectionStatusText(); device.isNotEmpty()) return device;
    return root_.selectionText();
}
void StatusBar::resized() {
    // Live's Status Bar at 100 %: round corner buttons, the message field, a second
    // field, the selected track's box; 22 pt fields with the frame's 8 pt around them.
    const int w = getWidth();
    infoToggle.setBounds(8, 9, 19, 19);
    detailToggle.setBounds(w - 27, 9, 19, 19);
    clipToggle.setBounds(secondField());
    mixerToggle.setBounds(w - 86, 11, 36, 16);
    // The arrow is drawn small (mixerOptionsArrow); the button takes the whole gap between the Mixer
    // View Control and the Device View's corner button, so a click near the arrow finds it.
    mixerOptions.setBounds(w - 50, 9, 20, 19);
    auto actions = messageField().withY(11).withHeight(16).reduced(4, 0);
    if (showExportedFile.isVisible()) {
        showExportedFile.setBounds(actions.removeFromRight(kShowInBrowserWidth));
        actions.removeFromRight(4);
    }
    if (cancelTrackRender.isVisible()) {
        cancelTrackRender.setBounds(actions.removeFromRight(64));
        actions.removeFromRight(4);
    }
    const bool showAudio = audioSettings.isVisible(), showIssues = playbackIssues.isVisible();
    if (showAudio) {
        const int availableWidth = showIssues ? actions.getWidth() / 2 : actions.getWidth();
        audioSettings.setBounds(actions.removeFromRight(std::min(98, availableWidth)));
        audioSettings.setButtonText(audioSettings.getWidth() >= 85 ? "Audio Settings" : "Audio");
        actions.removeFromRight(4);
    }
    if (showIssues) {
        playbackIssues.setBounds(actions.removeFromRight(125));
        playbackIssues.setButtonText(playbackIssues.getWidth() >= 110 ? playbackIssueLabel_ : juce::String("Issues"));
    }
}
void StatusBar::DetailButton::mouseUp(const juce::MouseEvent &e) {
    // A quick drag must be recognised before the button decides whether to click.
    if (clip_ && e.getPosition() != bar_.selectorLast_)
        bar_.mouseDrag(e);
    juce::TextButton::mouseUp(e);
}
void StatusBar::DetailButton::clicked(const juce::ModifierKeys &mods) {
    // Letting go after a drag in the Clip View selector only finishes the drag.
    if (clip_ && std::exchange(bar_.selectorDragged_, false))
        return;
    bar_.chooseDetailView(clip_, mods);
}
void StatusBar::chooseDetailView(bool clip, const juce::ModifierKeys &mods) {
    if (mods.isAltDown()) {
        const auto &state = root_.state();
        if (state.mixView && !state.mixViewDetached && !root_.setMixView(false, false))
            return;
        root_.setDetailViews(true, true);
    } else {
        root_.command(clip ? AppCommands::ToggleClipView : AppCommands::ToggleDeviceView);
    }
}
void StatusBar::mouseUp(const juce::MouseEvent &e) {
    if (e.eventComponent == this && std::exchange(devicePressed_, false) && deviceSelector().contains(e.getPosition()) &&
        !movedPastSlop(e))
        chooseDetailView(false, e.mods);
}
void StatusBar::mouseDown(const juce::MouseEvent &e) {
    if (e.eventComponent == this) {
        const bool overSelector = deviceSelector().contains(e.getPosition());
        devicePressed_ = overSelector && e.mods.isLeftButtonDown() && !e.mods.isPopupMenu();
        if (overSelector && e.mods.isPopupMenu()) {
            auto menu = root_.devices.deviceMenu();
            if (menu.getNumItems() == 0) return;
            if (onDeviceMenu)
                onDeviceMenu(std::move(menu));
            else
                menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetScreenArea(localAreaToGlobal(deviceSelector())));
        }
        return;
    }
    if (e.eventComponent != &clipToggle)
        return;
    selectorLast_ = e.getPosition();
    selectorDragged_ = false;
}
void StatusBar::mouseDrag(const juce::MouseEvent &e) {
    // The docked Mix View hides the Clip View: there the selector is only a button back to it.
    const auto &state = root_.state();
    if (e.eventComponent != &clipToggle || !state.clipView || (state.mixView && !state.mixViewDetached))
        return;
    const auto at = e.getPosition();
    if (!selectorDragged_ && !movedPastSlop(e))
        return;
    selectorDragged_ = true;
    const double width = std::max(1, secondField().reduced(5, 4).getWidth());
    root_.clipView.selectorDrag(static_cast<double>(at.x - selectorLast_.x) / width, at.y - selectorLast_.y);
    selectorLast_ = at;
    repaint();
}
juce::Rectangle<float> StatusBar::clipViewFrame() const {
    const auto *clip = root_.clipView.details();
    if (clip == nullptr || !root_.state().clipView || clip->lengthTicks.value_or(0) <= 0)
        return {};
    const auto inner = secondField().reduced(5, 4).toFloat();
    const auto shown = root_.clipView.shownSpan();
    const double start = static_cast<double>(clip->posTicks.value_or(0)), length = static_cast<double>(*clip->lengthTicks);
    const double from = std::clamp((static_cast<double>(shown.first) - start) / length, 0., 1.);
    const double to = std::clamp((static_cast<double>(shown.second) - start) / length, 0., 1.);
    if (to <= from)
        return {};
    return {inner.getX() + inner.getWidth() * static_cast<float>(from), inner.getY() - 1.f,
            std::max(2.f, inner.getWidth() * static_cast<float>(to - from)), inner.getHeight() + 2.f};
}
void StatusBar::setExportProgress(std::optional<int> percent) {
    if (percent)
        setExportedFile({});
    if (exportPercent_ == percent)
        return;
    exportPercent_ = percent;
    exportProgressText_ = percent ? "Exporting " + juce::String(*percent) + "%" : juce::String{};
    repaint();
}
void StatusBar::finishExport(std::string message, std::filesystem::path output) {
    setExportProgress(std::nullopt);
    setExportedFile(std::move(output));
    root_.say(std::move(message));
}
void StatusBar::setTrackRenderProgress(juce::String text, bool canCancel) {
    if (trackRenderProgress_ == text && cancelTrackRender.isEnabled() == canCancel)
        return;
    const bool relayout = trackRenderProgress_.isEmpty() != text.isEmpty();
    trackRenderProgress_ = std::move(text);
    cancelTrackRender.setVisible(trackRenderProgress_.isNotEmpty());
    cancelTrackRender.setEnabled(canCancel);
    if (relayout)
        resized();
    repaint();
}
void StatusBar::setExportedFile(std::filesystem::path output) {
    if (!output.is_absolute())
        output.clear();
    if (output == exportedFile_)
        return;
    exportedFile_ = std::move(output);
    showExportedFile.setVisible(!exportedFile_.empty());
    if (showExportedFile.isVisible()) {
        const auto filename = juce::String::fromUTF8(media::pathUtf8(exportedFile_.filename()).c_str());
        showExportedFile.setTooltip("Show " + filename + " in the Browser.");
    }
    resized();
    repaint();
}
bool StatusBar::canShowDropFeedback() const {
    return audioDeviceProblem_.isEmpty() && cueOutputProblem_.isEmpty() && root_.error().empty();
}
void StatusBar::paint(juce::Graphics &g) {
    g.fillAll(look::frame);
    const int w = getWidth();
    const auto message = messageField();
    const juce::Rectangle<int> second = secondField(), track(w - 162, 8, 124, 22);
    for (auto r : {message, second, track}) {
        g.setColour(look::band);
        g.fillRect(r);
        g.setColour(look::panel);
        g.fillRect(r.reduced(3));
    }
    const bool showDropHint = root_.arrangement.canvas.multiFilePreview() && canShowDropFeedback();
    if (showDropHint) {
        g.setColour(look::accent);
        g.fillRect(message.reduced(3));
    }
    // The Mixer View Control's arrow, pointing down to its menu.
    // The Clip View Selector: the shown clip in miniature, in its colour; lit while the
    // Clip View is open.
    controls::button(g, second.reduced(2).toFloat(),
                     controls::stateOf(clipToggle.getToggleState(), clipToggle.isOver(), clipToggle.isDown(),
                                       clipToggle.isEnabled()));
    if (const auto *clip = root_.clipView.details(); clip != nullptr && clip->lengthTicks.value_or(0) > 0) {
        const auto inner = second.reduced(5, 4).toFloat();
        const double length = static_cast<double>(*clip->lengthTicks);
        const auto range = keyRange(clip->notes);
        const auto ink = root_.clipView.colour().darker(0.45f);
        g.setColour(ink);
        if (root_.clipView.audio()) {
            if (const auto *node = root_.clipView.node())
                root_.arrangement.canvas.paintWaveform(g, *node, node->muted, node->posTicks, inner.getX(), inner.getRight(),
                                                       inner.getY(), inner.getBottom(), ink);
        } else if (!range)
            g.fillRect(inner.withSizeKeepingCentre(inner.getWidth(), 2.f));
        else
            for (const auto &note : clip->notes) {
                const double from = static_cast<double>(note.startTicks - clip->startMarkerTicks) / length;
                const double to = from + static_cast<double>(note.durationTicks) / length;
                if (to <= 0 || from >= 1)
                    continue;
                const float span = static_cast<float>(std::max(1, range->high - range->low));
                const float y = inner.getBottom() - 2.f -
                                (inner.getHeight() - 2.f) * static_cast<float>(note.key - range->low) / span;
                const float x0 = inner.getX() + inner.getWidth() * static_cast<float>(std::max(0., from));
                const float x1 = inner.getX() + inner.getWidth() * static_cast<float>(std::min(1., to));
                g.fillRect(x0, y, std::max(1.f, x1 - x0), 2.f);
            }
    }
    if (const auto frame = clipViewFrame(); !frame.isEmpty()) {
        // The part of the clip the Clip View's editor shows.
        g.setColour(look::text.withAlpha(0.75f));
        g.drawRect(frame, 1.f);
    }
    {
        // As the shared chooser's arrow (language.png part D): a chevron half as tall as it is wide.
        const auto a = mixerOptionsArrow();
        const float top = a.getCentreY() - a.getWidth() / 4;
        juce::Path arrow;
        arrow.startNewSubPath(a.getX(), top);
        arrow.lineTo(a.getCentreX(), top + a.getWidth() / 2);
        arrow.lineTo(a.getRight(), top);
        g.setColour(look::textDim);
        g.strokePath(arrow, juce::PathStrokeType(look::line, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    // The corner buttons: round, in the shared button's colours, with Live's triangles.
    for (juce::TextButton *b : std::initializer_list<juce::TextButton *>{&infoToggle, &detailToggle}) {
        const auto c = b->getBounds().toFloat();
        const auto state = controls::stateOf(false, b->isOver(), b->isDown(), b->isEnabled());
        controls::roundButton(g, c, state);
        look::triangle(g, c.reduced(5.f), -juce::MathConstants<float>::halfPi, controls::labelColour(state));
    }
    g.setColour(look::text);
    g.setFont(look::font(look::fontHeading));
    const auto actionWidth = (audioSettings.isVisible() ? audioSettings.getWidth() + 4 : 0) +
                             (playbackIssues.isVisible() ? playbackIssues.getWidth() + 4 : 0) +
                             (showExportedFile.isVisible() ? showExportedFile.getWidth() + 4 : 0) +
                             (cancelTrackRender.isVisible() ? cancelTrackRender.getWidth() + 4 : 0);
    auto textArea = message.reduced(8, 0).withTrimmedRight(actionWidth);
    if (exportProgressText_.isNotEmpty())
        g.drawText(exportProgressText_, textArea.removeFromLeft(128), juce::Justification::centredLeft);
    if (trackRenderProgress_.isNotEmpty())
        g.drawText(trackRenderProgress_, textArea.removeFromLeft(std::max(250, textArea.getWidth() / 2)),
                   juce::Justification::centredLeft);
    if (showDropHint) g.setColour(look::ink);
    g.drawText(messageText(), textArea, juce::Justification::centredLeft);
    g.setColour(look::text);
    // The selected track's name, as Live shows it at the right.
    const auto rows = root_.arrangement.geometry.rows(root_.reader());
    if (const auto i = rows.find(root_.arrangement.geometry.selection.track); i < rows.size()) {
        g.setFont(look::font(look::fontBody));
        g.drawText(juce::String::fromUTF8(displayName(rows[i].track->name, rows[i].number()).c_str()),
                   track.reduced(6, 0).withWidth(44), juce::Justification::centredLeft);
    }
}
BrowserResizer::BrowserResizer(AdiRootComponent &root) : root_(root) {
    setTitle("Browser width");
    setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
}
void BrowserResizer::mouseDown(const juce::MouseEvent &event) {
    if (!event.mods.isLeftButtonDown() || root_.browserArea().isEmpty()) return;
    const auto &panels = root_.state().panels;
    const int direction = panels.slotOf(Panel::Browser) == 0 ? 1 : -1;
    drag_ = Drag{root_.browserArea().getWidth() + look::gap, panels.find(Panel::Browser)->width, direction};
}
void BrowserResizer::mouseDrag(const juce::MouseEvent &event) {
    if (drag_)
        root_.resizeBrowser(drag_->visibleWidth + drag_->direction * event.getDistanceFromDragStartX());
}
void BrowserResizer::mouseUp(const juce::MouseEvent &event) {
    if (!drag_) return;
    const auto changed = [this] { return root_.state().panels.find(Panel::Browser)->width != drag_->storedWidth; };
    // A release may carry the last movement. A click alone keeps the preferred width in a narrow window.
    if (event.getDistanceFromDragStartX() != 0 || changed())
        mouseDrag(event);
    if (changed())
        (void)root_.persist();
    drag_.reset();
}
BrowserShowButton::BrowserShowButton(AdiRootComponent &root) : juce::Button("Show Browser"), root_(root) {
    setTitle("Browser");
    setTooltip("Shows the Browser. Ctrl/Cmd+Alt+B.");
    // The key and the View menu reach it; Tab keeps to the controls it always had.
    setWantsKeyboardFocus(false);
}
void BrowserShowButton::paintButton(juce::Graphics &g, bool over, bool down) {
    // The Browser's own round button (BrowserPanel::paint), at the same place in the same size.
    const auto state = controls::stateOf(false, over, down, isEnabled());
    controls::roundButton(g, {0, 0.5f, 19, 19}, state);
    look::triangle(g, {7, 5.5f, 7, 9}, 0, controls::labelColour(state));
}
void BrowserShowButton::clicked() { root_.command(AppCommands::ToggleBrowser); }

AdiRootComponent::AdiRootComponent(engine::ProjectView &view, OpSubmitter &submitter,
                                   TransportMailbox &mailbox, AppCommands &commands,
                                   ViewStateStore &persistence, SessionState &session,
                                   std::string window, DesktopDefaults defaults)
    : transport(*this), status(*this), arrangement(*this), devices(*this), dockResizer(*this),
      mixer(*this), view_(view), submitter_(submitter), mailbox_(mailbox),
      commands_(commands), persistence_(persistence), session_(session),
      window_(std::move(window)),
      state_(persistence.load(window_, defaults)), infoShown_(commands.infoView()) {
    // Live's look for everything this window holds (ui_look.hpp).
    setLookAndFeel(&look::liveLook());
    browser.syncPreviewToggle();
    undoHistory.setLookAndFeel(&look::liveLook());
    auto& store = submitter_.store();
    if (store.db().tableExists("groove_pool")) {
        browser.enableGrooves();
        grooves.enable();
        addChildComponent(grooves);
    }
    const auto opening = store.openingHistory();
    undoHistory.openingHead = opening ? opening->seq : OpJournal(store).headSeq();
    if (!opening && !store.readOnly())
        store.retainOpeningHistory(undoHistory.openingHead);
    undoHistory.openedUtc = juce::Time::currentTimeMillis() * 1000;
    undoHistory.read = [this] { return submitter_.timeline(); };
    undoHistory.isDeleteKey = [this](const juce::KeyPress &key) {
        return commands_.manager.getKeyMappings()->findCommandForKeyPress(key) == AppCommands::DeleteTrack;
    };
    undoHistory.restore = [this](std::int64_t txn) {
        return txn == 0 ? restoreHistoryHead(std::nullopt) : restoreStep(txn);
    };
    undoHistory.restoreOpening = [this] { return restoreHistoryHead(undoHistory.openingHead); };
    if (!submitter_.store().readOnly()) {
        undoHistory.dropBranch = [this](std::int64_t id) {
            if (recordingHoldsHistory())
                return fail(kRecordingHistoryMessage);
            const auto result = History(submitter_.store()).dropBranch(id);
            if (!result.ok)
                return fail(result.error);
            say({});
            commands_.manager.commandStatusChanged();
            return true;
        };
        undoHistory.restoreKeptRedo = [this](std::int64_t id) {
            return restoreHistory([this, id] {
                return submitter_.restoreKeptRedo(id);
            }, [this, id] {
                return restoreStoredHistory && restoreStoredHistory(HistoryKeptRedoTarget{id});
            });
        };
        undoHistory.revertSnapshot = [this](std::int64_t id) {
            return restoreHistory([this, id] {
                return submitter_.revertSnapshot(id, juce::Time::currentTimeMillis() * 1000);
            }, [this, id] {
                return restoreStoredHistory && restoreStoredHistory(HistorySnapshotTarget{id});
            });
        };
        undoHistory.renameSnapshot = [this](std::int64_t id, const std::string &name) {
            if (recordingHoldsHistory())
                return fail(kRecordingHistoryMessage);
            const auto result = History(submitter_.store()).renameSnapshot(id, name);
            return result.ok || fail(result.error);
        };
        undoHistory.removeSnapshot = [this](std::int64_t id) {
            if (recordingHoldsHistory())
                return fail(kRecordingHistoryMessage);
            const auto result = History(submitter_.store()).removeSnapshot(id);
            return result.ok || fail(result.error);
        };
    }
    setOpaque(true);
    setWantsKeyboardFocus(true);
    // Tab moves within the window's own controls, and Wrap Tab Navigation wraps or stops at
    // their ends (§41.1.1), whatever else shares the native window.
    setFocusContainerType(FocusContainerType::keyboardFocusContainer);
    addAndMakeVisible(transport);
    addAndMakeVisible(status);
    addChildComponent(undoHistory);
    undoHistory.setAlwaysOnTop(true);
    addAndMakeVisible(browser);
    addChildComponent(browserResizer);
    addChildComponent(browserShow);
    addAndMakeVisible(arrangement);
    addAndMakeVisible(devices);
    addChildComponent(infoSpectrum);
    addChildComponent(infoEditor_);
    infoEditor_.setComponentID("objectInfo");
    infoEditor_.setTitle("Edit Info Text");
    infoEditor_.setMultiLine(true, true);
    infoEditor_.setReturnKeyStartsNewLine(true);
    infoEditor_.onFocusLost = [this] { finishObjectInfo(true); };
    infoEditor_.onEscapeKey = [this] { finishObjectInfo(false); };
    infoSpectrum.applyInputSettings(commandSettings());
    mixViewPanel.analysis.detail.view.applyInputSettings(commandSettings());
    applyInfoAnalyserMode();
    addAndMakeVisible(dockResizer);
    addChildComponent(clipView);
    addChildComponent(clipResizer);
    addAndMakeVisible(mixer);
    addAndMakeVisible(namesBar);
    namesBar.autoZoom.onClick = [this] { command(AppCommands::AutoZoom); };
    // The bar over the track names (the Arrangement sheet): Flip Sides; the track row's sections, which
    // repeat the View menu's toggles as Live's selectors do (manual 18.1); H and W; Automation Mode
    // and Lock Envelopes.
    namesBar.flip.onClick = [this] { command(AppCommands::SwapPanels); };
    namesBar.inOut.onClick = [this] { command(AppCommands::ToggleInOut); };
    namesBar.sends.onClick = [this] { command(AppCommands::ToggleMixerSends); };
    namesBar.returns.onClick = [this] { command(AppCommands::ToggleReturnTracks); };
    namesBar.mixer.onClick = [this] { command(AppCommands::ToggleTrackMixer); };
    namesBar.delay.onClick = [this] { command(AppCommands::ToggleTrackOptions); };
    namesBar.height.onClick = [this] { if (isEnabled()) arrangement.command(AppCommands::OptimizeHeight); };
    namesBar.width.onClick = [this] { if (isEnabled()) arrangement.command(AppCommands::OptimizeWidth); };
    namesBar.automation.onClick = [this] { setAutomationMode(!automationMode_); };
    namesBar.lock.onClick = [this] { command(AppCommands::LockEnvelopes); };
    namesBar.lock.setToggleState(commands_.envelopesLocked(), juce::dontSendNotification);
    // The Overview spans the track headers too, as Live's (ui_arrangement.hpp).
    addAndMakeVisible(arrangement.overview);
    addChildComponent(mixerView);
    addChildComponent(mixerViewResizer);
    addChildComponent(mixViewPanel);
    mixViewPanel.adoptViewState();
    arrangement.geometry.left = state_.timelineLeft;
    arrangement.geometry.scale = state_.pixelsPerQuarter;
    arrangement.geometry.height = state_.laneHeight;
    arrangement.geometry.heights = state_.laneHeights;
    arrangement.geometry.foldedTracks = state_.foldedTracks;
    arrangement.geometry.autoZoom = state_.autoZoom;
    arrangement.geometry.zoomHeight = state_.zoomHeight;
    arrangement.geometry.grid = {state_.gridSnap, state_.gridFixed, state_.gridTriplet, state_.gridNarrow,
                                 state_.gridFixedQuarters};
    clipView.applyState(state_);
    reader_.emplace(view_.current());
    browser.setDrumRackAvailable(submitter_.store().db().tableExists("rack_drum_chains"));
    setSize(1200, 720);
    refreshHistoryControls();
    frame();
    juce::Desktop::getInstance().addFocusChangeListener(this);
    addMouseListener(&focusMarkClicks_, true);
}
// A component that goes away with the keyboard in it hands the keyboard to its parent. While the window is
// taken down, that parent has already lost its own lists: nothing in it takes the keyboard any more.
static void refuseKeyboard(juce::Component &component) {
    component.setWantsKeyboardFocus(false);
    for (auto *child : component.getChildren())
        refuseKeyboard(*child);
}
AdiRootComponent::~AdiRootComponent() {
    refuseKeyboard(*this);
    refuseKeyboard(mixViewPanel);   // it may stand in a window of its own
    infoEditor_.onFocusLost = nullptr;
    midiMap_.reset();
    arrangement.dismissPopups();
    clipView.dismissPopups();
    juce::PopupMenu::dismissAllActiveMenus();
    removeMouseListener(&focusMarkClicks_);
    playbackProblemsWindow_.reset();
    juce::Desktop::getInstance().removeFocusChangeListener(this);
    releaseComputerMidiKeys();
    try {
        (void)flushPersist();
    } catch (...) {}
    mixViewPanel.stack.persistWindowControls();
    commands_.detach(*this);
    setLookAndFeel(nullptr);
    undoHistory.setLookAndFeel(nullptr);
}
void AdiRootComponent::refreshPlaybackProblemList() {
    if (!playbackProblemsWindow_)
        return;
    auto *list = static_cast<juce::TextEditor *>(playbackProblemsWindow_->getContentComponent());
    juce::StringArray reasons;
    for (const auto &reason : status.playbackProblemMessages())
        reasons.add(juce::String(reason));
    list->setText(reasons.isEmpty() ? juce::String("No playback problems.") : reasons.joinIntoString("\n\n"), false);
}
void AdiRootComponent::showPlaybackProblems() {
    if (!playbackProblemsWindow_) {
        auto list = std::make_unique<juce::TextEditor>();
        list->setTitle("Playback problem details");
        list->setMultiLine(true, true);
        list->setReadOnly(true);
        list->setCaretVisible(false);
        list->setScrollbarsShown(true);
        list->setSize(540, 260);
        juce::DialogWindow::LaunchOptions options;
        options.dialogTitle = "Playback issues";
        options.content.setOwned(list.release());
        options.componentToCentreAround = getTopLevelComponent();
        options.associatedComponent = getTopLevelComponent();
        options.escapeKeyTriggersCloseButton = true;
        options.useNativeTitleBar = true;
        options.resizable = true;
        playbackProblemsWindow_.reset(options.create());
        playbackProblemsWindow_->setLookAndFeel(&look::liveLook());
        refreshPlaybackProblemList();
    }
    playbackProblemsWindow_->setVisible(true);
    playbackProblemsWindow_->toFront(true);
}
bool AdiRootComponent::loadDeviceWithStatus(std::string factoryName, const std::function<bool()> &load) {
    // Browser insertion allocates a new device ID above the project's existing devices.
    const auto newest = [this]() -> const rows::Device * {
        if (!trackRenderDocument_)
            return nullptr;
        const auto &deviceRows = trackRenderDocument_->session().model().devices;
        const auto found = std::ranges::max_element(deviceRows, {}, &rows::Device::id);
        return found == deviceRows.end() ? nullptr : &*found;
    };
    const auto *previous = newest();
    const auto before = previous ? previous->id : 0;
    const auto previousMessage = error_;
    const juce::Component::SafePointer<AdiRootComponent> alive(this);
    if (!load())
        return false;
    if (!alive)
        return true;
    // With no new device to name, a successful load still clears an older status, as before; a word
    // the load wrote itself (a plug-in kept as a bypassed placeholder says why) stays.
    const auto *added = trackRenderDocument_ ? newest() : nullptr;
    const auto *entry = added && added->id > before ? trackRenderDocument_->session().entryFor(added->id) : nullptr;
    if (!entry || entry->placeholder) {
        if (error_ == previousMessage)
            say({});
        return true;
    }
    if (!added->presetName.empty())
        factoryName = added->presetName;
    auto message = "Using Default Preset " + factoryName + ".";
    if (!error_.empty() && error_ != previousMessage)
        message += " " + error_;
    say(std::move(message));
    return true;
}
AdiRootComponent::RackMenu AdiRootComponent::rackMenu(std::int64_t device) const {
    RackMenu menu;
    if (!trackRenderDocument_) return menu;
    for (const auto &row : trackRenderDocument_->session().model().deviceChains)
        if (row.parentDeviceId == device) menu.chains.push_back(row);
    if (!menu.chains.empty()) {
        auto &store = trackRenderDocument_->store();
        menu.colors = !store.readOnly() && store.db().tableExists("device_chain_colors");
    }
    return menu;
}
bool AdiRootComponent::insertDevice(const std::string &uid, std::int64_t track, std::optional<std::int64_t> before,
                                    bool newInstrumentTrack) {
    const auto *info = uid == kDrumRackUid ? &kDrumRackInfo : findBrowserDevice(uid);
    const std::string name = info != nullptr ? std::string(info->name) : std::string("the device");
    if (!loadBuiltin)
        return fail("Devices load in the application.");
    const auto current = view_.current();
    if (track != 0 && (!current || current->findTrack(track) == nullptr))
        return fail("Select a track to load " + name + " onto.");
    const juce::Component::SafePointer<AdiRootComponent> alive(this);
    if (!loadDeviceWithStatus(name, [&] { return loadBuiltin(uid, {track, before, newInstrumentTrack}); }))
        return false;
    if (alive) {
        // The strip updates on the next frame and the browser keeps focus.
        devices.repaint();
    }
    return true;
}
std::string AdiRootComponent::pluginWindowKey(std::int64_t device) { return "plugin:" + std::to_string(device); }
bool AdiRootComponent::pluginWindowOpen(std::int64_t device) const {
    return pluginHost != nullptr && pluginHost->live(pluginWindowKey(device));
}
void AdiRootComponent::enablementChanged() {
    if (pluginHost)
        pluginHost->setPluginEditorsEnabled(isEnabled());
}
namespace {
void selectPluginWindowTrack(AdiRootComponent &root, std::int64_t device) {
    if (!root.commands().autoHidePluginWindows())
        return;
    const auto feed = root.devices.publication ? root.devices.publication() : nullptr;
    const auto *d = feed ? publishedDevice(*feed, device) : nullptr;
    if (!d || d->track == 0 || d->track == root.arrangement.geometry.selection.track ||
        !root.reader().findTrack(d->track))
        return;
    auto &sel = root.arrangement.geometry.selection;
    sel.clearMaterial();
    sel.track = d->track;
    sel.toTrack = 0;
    sel.picked.clear();
    root.publishSelection();
}
} // namespace
bool AdiRootComponent::openPluginWindow(std::int64_t device) {
    if (!isEnabled())
        return false;
    if (!pluginWindowOpen(device)) return togglePluginWindow(device, false);
    selectPluginWindowTrack(*this, device);
    pluginWindowsShown_ = true;
    commands_.manager.commandStatusChanged();
    followPluginWindows();
    if (auto *window = pluginHost->window(pluginWindowKey(device))) window->toFront(true);
    return true;
}
std::string AdiRootComponent::pluginWindowTitle(const DevicePanelData &device) const {
    const auto *track = reader().findTrack(device.track);
    return track ? device.name + "/" + shownName(arrangement.geometry, reader(), track->id) : device.name;
}
bool AdiRootComponent::togglePluginWindow(std::int64_t device, bool several) {
    if (!isEnabled())
        return false;
    if (pluginHost == nullptr || !pluginEditor)
        return fail("Plug-in windows open in the application.");
    const auto key = pluginWindowKey(device);
    const auto safe = juce::Component::SafePointer<AdiRootComponent>(this);
    auto *host = pluginHost;
    if (host->contains(key)) {
        const bool wasLive = host->live(key);
        host->close(key);
        if (!safe || pluginHost != host)
            return false;
        if (wasLive || host->contains(key))
            return wasLive;
    }
    if (openingPluginWindow_)
        return false;
    openingPluginWindow_ = true;
    const juce::ScopeGuard opening{[safe] {
        if (safe)
            safe->openingPluginWindow_ = false;
    }};
    // The editor first: a plug-in that has none refuses before any other window closes.
    std::string why;
    auto editor = pluginEditor(device, why);
    const juce::ScopeGuard abandon{[&editor] {
        if (editor.onClose) {
            editor.view.reset();
            editor.onClose(false);
        }
    }};
    if (!safe || pluginHost != host)
        return false;
    if (!isEnabled())
        return false; // The plug-in's opener may have pumped messages that started Export.
    if (!editor.view)
        return fail(why.empty() ? "This device has no plug-in window." : why);
    // One plug-in window at a time unless Multiple Plug-In Windows is on, or Ctrl/Cmd is held
    // (manual 23.3.1.1).
    if (!several && !commands_.multiplePluginWindows()) {
        for (const auto &other : host->keys("plugin:")) {
            host->close(other);
            if (!safe || pluginHost != host)
                return false;
        }
    }
    std::string title;
    if (const auto feed = devices.publication ? devices.publication() : nullptr)
        if (const auto *d = publishedDevice(*feed, device))
            title = pluginWindowTitle(*d);
    auto frameEditor = std::move(editor.frame);
    auto gone = std::move(editor.gone);
    const bool resizable = editor.resizable;
    // The window's own clock runs the editor's; an error it reports goes to the Status Bar once;
    // an editor the plug-in has dropped takes its window with it, at the next collect.
    auto onFrame = [safe, key, frameEditor, gone, said = std::make_shared<std::string>()](const SnapshotReader &) {
        if (!safe)
            return;
        if (frameEditor) {
            const auto error = frameEditor();
            if (!error.empty() && error != *said) {
                *said = error;
                safe->say(error);
            }
        }
        if (gone && gone() && safe->pluginHost != nullptr) {
            safe->say("The plug-in closed its window.");
            safe->pluginHost->requestClose(key);
        }
    };
    const bool opened = host->openView(key, device, std::move(editor.view), std::move(onFrame), false, title,
                                       resizable, std::exchange(editor.onClose, {}), std::move(editor.alive));
    if (!safe || pluginHost != host)
        return false;
    if (!opened)
        return fail("The plug-in window could not open.");
    pluginHost->setAlwaysOnTop(key, commands_.pluginWindowsOnTop());
    selectPluginWindowTrack(*this, device);
    // A window opened on purpose shows, and with it the others Show/Hide had hidden.
    pluginWindowsShown_ = true;
    commands_.manager.commandStatusChanged();
    followPluginWindows();
    devices.repaint();
    return true;
}
void AdiRootComponent::pluginAdded(std::int64_t device) {
    if (!commands_.autoOpenPluginWindows() || pluginHost == nullptr || !pluginEditor)
        return;
    autoOpen_ = device;
    autoOpenFrames_ = 60;
}
void AdiRootComponent::followPluginWindows() {
    if (!isEnabled())
        return;
    // Auto-Open (WIN-03): the added plug-in's window, once the feed knows its track and name for the
    // title. One the feed never shows within the frames given is let go.
    if (autoOpen_ != 0) {
        const auto feed = devices.publication ? devices.publication() : nullptr;
        bool known = false;
        if (feed)
            if (const auto *d = publishedDevice(*feed, autoOpen_))
                known = d->plugin;
        if (known || --autoOpenFrames_ <= 0) {
            const auto device = std::exchange(autoOpen_, 0);
            if (known && pluginHost != nullptr && !pluginHost->live(pluginWindowKey(device)))
                togglePluginWindow(device, false); // one with no editor says so, as its wrench would
        }
    }
    // Auto-Hide Plug-In Windows (manual 23.3.1.1): only the selected track's show; Show/Hide
    // Plug-In Windows hides them all. Always on top follows the setting.
    if (pluginHost == nullptr)
        return;
    const auto keys = pluginHost->keys("plugin:");
    if (keys.empty())
        return;
    const auto feed = devices.publication ? devices.publication() : nullptr;
    const auto selected = arrangement.geometry.selection.track;
    for (const auto &key : keys) {
        if (!pluginHost->live(key))
            continue;
        const auto id = std::stoll(key.substr(7));
        std::int64_t track = 0;
        if (feed)
            if (const auto *d = publishedDevice(*feed, id)) {
                track = d->track;
                if (auto *window = pluginHost->window(key)) {
                    const juce::String title(pluginWindowTitle(*d));
                    if (window->getName() != title) window->setName(title);
                }
            }
        const bool show = pluginWindowsShown_ && (!commands_.autoHidePluginWindows() || track == selected);
        if (pluginHost->shown(key) != show)
            pluginHost->show(key, show);
        if (pluginHost->alwaysOnTop(key) != commands_.pluginWindowsOnTop())
            pluginHost->setAlwaysOnTop(key, commands_.pluginWindowsOnTop());
    }
}
void AdiRootComponent::vblankFrame() noexcept {
    vblankFrame_ = true;
    frame();
    vblankFrame_ = false;
}
void AdiRootComponent::frame() noexcept {
    // A frame comes between two gestures: a save from now on clears what the last one said (SC-699).
    saidSinceViewSave_ = false;
    browser.pollLibraryTransfer();
    browser.syncPreviewToggle();
    status.expireZoom();
    // Root owns exactly one reader for the presented frame; descendants borrow it.
    // JUCE may paint after this callback, so it remains alive until the next frame.
    reader_.emplace(view_.current());
    if (tapPlayAtMs_) {
        if (mailbox_.desiredPlaying() || !flag(commands_.settings(), "record.startPlaybackWithTapTempo", false))
            tapPlayAtMs_.reset();
        else if (input.ms() >= *tapPlayAtMs_) {
            tapPlayAtMs_.reset();
            command(AppCommands::PlayStop);
        }
    }
    const auto outputs = physicalOutputChannels ? physicalOutputChannels() : std::nullopt;
    if (const auto *snapshot = reader_->get(); snapshot && snapshot->cue.cueMode && outputs &&
        !hasSeparateCueOutput(*outputs, submitter_.store())) {
        if (submitCue(cueModeEdit(*snapshot, false), "Cue Switches need an open project."))
            reader_.emplace(view_.current());
    }
    std::optional<int> missingCue;
    bool monoCue = false;
    if (const auto *snapshot = reader_->get(); snapshot != nullptr && outputs) {
        const int first = snapshot->cue.firstOutputChannel;
        monoCue = snapshot->cue.monoOutput;
        if (monoCue ? outputs->packedMono(first) < 0
                    : !outputs->pairConfigured(first) || outputs->packedPair(first) < 0)
            missingCue = first;
    }
    status.setMissingCueOutput(missingCue, monoCue);
    if (automationMode_)
        refreshAdditionalAutomationLanes();
    const auto generation = view_.generation();
    const bool generationChanged = generation_ != generation;
    if (generationChanged) {
        generation_ = generation;
        // The project view's tree follows the project: tracks come and go, groups with them.
        arrangement.applyView();
        // A newly inserted track brought into sight above the foot, now that the rows hold it.
        if (arrangement.revealTrack != 0) {
            arrangement.reveal(arrangement.revealTrack);
            arrangement.revealTrack = 0;
        }
        // An open Undo History lists the step every edit, undo or redo made.
        if (undoHistory.isShowing())
            undoHistory.refresh();
        // A selected locator goes with its locator, however it left: Undo, Redo, a restored step, another window.
        if (arrangement.selectedLocator != 0) {
            const auto *snapshot = reader_->get();
            if (snapshot == nullptr || locatorById(locatorsOf(*snapshot), arrangement.selectedLocator) == nullptr) {
                arrangement.selectedLocator = 0;
                arrangement.repaint();
            }
        }
        dirty_.mark(DirtySet::All);
    }
    const bool playing = mailbox_.playing();
    const auto position = mailbox_.position();
    const double rate = mailbox_.sampleRate();
    if (playing != playing_ || position != position_ || rate != sampleRate_) {
        // Follow starts again whenever playback starts or stops (§6.2).
        if (playing != playing_) {
            arrangement.followPaused = false;
            if (playing)
                mixerView.resetPeakLevels();
        }
        if (arrangement.selectedLocator != 0 && (playing != playing_ || !playing))
            arrangement.repaint(arrangement.topButton(ArrangementView::TopButton::Set).getSmallestIntegerContainer());
        // SC-1741: the output rate can switch a loop between streamed and prepared playback.
        if (rate != sampleRate_)
            dirty_.mark(DirtySet::Content);
        sampleRate_ = rate;
        playing_ = playing;
        position_ = position;
        dirty_.mark(DirtySet::Transport);
    }
    // Selection is the session's (ADR-0021): present it again when it changed, from
    // this window or any other.
    const bool selectionChanged = selectionGeneration_ != session_.generation();
    if (selectionChanged) {
        selectionGeneration_ = session_.generation();
        arrangement.geometry.selection = session_.selection();
        dirty_.mark(DirtySet::Layout);
    }
    if (generationChanged || selectionChanged)
        reconcileSelection(false);
    const bool envelopesLocked = commands_.envelopesLocked();
    if (namesBar.lock.getToggleState() != envelopesLocked)
        namesBar.lock.setToggleState(envelopesLocked, juce::dontSendNotification);
    // The Info View and density are app-scoped and can change in another window.
    const bool showInfo = commands_.infoView();
    if (infoShown_ != showInfo || appliedDensity_ != look::densityId()) {
        const bool openingInfo = showInfo && !infoShown_;
        infoShown_ = showInfo;
        if (openingInfo && state_.panels.find(Panel::Browser)->collapsed)
            (void)toggle(Panel::Browser);
        resized();
    }
    if (!infoArea_.isEmpty()) {
        const auto mouse = juce::Desktop::getInstance().getMainMouseSource();
        auto *target = mouse.getComponentUnderMouse();
        hover(target, target ? target->getLocalPoint(nullptr, mouse.getScreenPosition().roundToInt()) : juce::Point<int>{});
    }
    infoSpectrum.setVisible(!infoArea_.isEmpty() && infoText_.isEmpty());
    if (infoResetDue_ && juce::Time::getCurrentTime() >= *infoResetDue_) {
        infoResetDue_.reset();
        resetInfoAnalyser();
    }
    if (persistDeferred_ && persistDue_ && std::chrono::steady_clock::now() >= *persistDue_) {
        try {
            (void)flushPersist();
        } catch (...) {}
    }
    if (infoSpectrum.isVisible()) {
        const auto &analysis = mixViewPanel.analysis;
        const auto &settings = analysis.detail;
        infoSpectrum.setSource(settings.point());
        infoSpectrum.setChannel(settings.view.channel());
        infoSpectrum.setPalette(settings.view.palette(), settings.view.paletteReversed());
        infoSpectrum.setSpectrumSlope(settings.view.spectrumSlope());
        const auto &snapshot = reader();
        infoSpectrum.present(sharedAnalysis, analysis.target(snapshot, analysisTrack(snapshot), analysisTrack(snapshot, true)));
        infoSpectrum.frame();
    }
    // Live's Follow (§6.2): the arrangement keeps the playhead on screen while it plays,
    // unless an edit, a sideways scroll or a click on the ruler paused it.
    if (arrangement.isVisible() && state_.follow && playing_ && !arrangement.followPaused &&
        arrangement.follow(timelineTick(), commands_.followByPage()))
        dirty_.mark(DirtySet::Content);
    // Cross-view selection navigation has a destination. Edits and Undo can restore selections without scrolling.
    const auto selectedTrack = session_.selection().track;
    if (arrangement.isVisible()) {
        if (const auto track = std::exchange(revealInLanes_, 0); track != 0 && track == selectedTrack &&
            arrangement.reveal(track, false))
            dirty_.mark(DirtySet::Layout);
    }
    lastDrain_ = dirty_.drain();
    arrangement.frame((lastDrain_ & (DirtySet::Layout | DirtySet::Content)) != 0);
    devices.frame(arrangement.geometry.selection.track);
    // The Clip View follows the selected clip and the project, shown or not: the Status Bar's
    // selector draws the same clip.
    {
        const auto shown = clipView.clip();
        clipView.frame(reader());
        transport.refreshScale();
        grooves.frame();
        if (shown != clipView.clip() || (lastDrain_ & DirtySet::Content) != 0)
            status.repaint();
    }
    if (vblankFrame_)
        windowFollower_.triggerAsyncUpdate(); // not inside JUCE's vblank listener walk (A28)
    else
        followPluginWindows();
    const bool mixerChanged = (lastDrain_ & (DirtySet::Layout | DirtySet::Content)) != 0;
    mixerPeaks.begin();
    mixer.frame(mixerChanged, &mixerPeaks);
    if (mixerView.isVisible()) {
        if (const auto track = std::exchange(revealInMixer_, 0); track != 0 && track == selectedTrack &&
            arrangement.geometry.inView(track))
            mixerView.reveal(arrangement.geometry.rows(reader()).find(track));
        mixerView.frame(mixerChanged, &mixerPeaks);
    }
    refreshMixerStatus();
    transport.refreshFollow();
    // In its own window the floating host drives its frame.
    if (mixViewPanel.isVisible() && mixViewPanel.getParentComponent() == this)
        mixViewPanel.frame(reader());
    const auto countIn = mailbox_.countInPosition();
    transport.position.setCountInPosition(countIn);
    transport.play.setCountInPulse(countIn.bar < 0, countIn.bar < 0 && countIn.sixteenth == 1);
    if (lastDrain_ & DirtySet::Transport) {
        transport.refresh();
        transport.repaint();
    }
    if (lastDrain_ & DirtySet::Status)
        status.repaint();
    if (lastDrain_ & (DirtySet::Layout | DirtySet::Content))
        repaint();
}
void AdiRootComponent::hover(juce::Component *c, juce::Point<int> position) {
    // A boxed analyzer never replaces itself with its own Info tooltip.
    if (c == &infoSpectrum || (c && infoSpectrum.isParentOf(c))) c = nullptr;
    if (c != nullptr && (c == this || !isParentOf(c) || !c->getLocalBounds().contains(position)))
        c = nullptr;
    // The nearest element that can describe itself, as Live's Info View does.
    auto *target = c;
    while (target && target != this && dynamic_cast<juce::TooltipClient *>(target) == nullptr)
        target = target->getParentComponent();
    if (target == this ||
        (target == &arrangement.canvas && !arrangement.canvas.hasInfoAt(target->getLocalPoint(c, position))) ||
        (target == &browser && !browser.hasInfoAt(target->getLocalPoint(c, position))))
        target = nullptr;
    juce::String mixerTitle;
    if (c) {
        auto *strip = dynamic_cast<MixerStrip *>(c);
        if (!strip) strip = c->findParentComponentOfClass<MixerStrip>();
        if (strip) mixerTitle = strip->infoTitleAt(c, strip->getLocalPoint(c, position));
    }
    // The kind is a literal. Even an empty owning string can allocate a Debug iterator proxy.
    std::pair<std::string_view, std::int64_t> owner{};
    if (c && hasObjectInfo()) {
        auto *panel = dynamic_cast<DevicePanelView *>(c);
        if (!panel) panel = c->findParentComponentOfClass<DevicePanelView>();
        auto *channel = dynamic_cast<MixerStrip *>(c);
        if (!channel) channel = c->findParentComponentOfClass<MixerStrip>();
        if (panel)
            owner = {"device", panel->id};
        else if (channel)
            owner = {"track", channel->track()};
        else if (c == &arrangement.canvas || c == &arrangement.headers) {
            const auto &geo = arrangement.geometry;
            if (const auto *track = geo.trackAt(reader(), position.y)) {
                owner = {"track", track->id};
                if (c == &arrangement.canvas)
                    if (const auto *clip = geo.hit(*track, geo.tick(position.x)))
                        owner = {"clip", clip->id};
            }
        }
    }
    if (target == hovered_ && mixerTitle == mixerInfoTitle_ && owner.first == hoveredOwner_.first &&
        owner.second == hoveredOwner_.second && (!owner.second || infoGeneration_ == committedGeneration()))
        return;
    infoGeneration_ = committedGeneration();
    hoveredOwner_.first.assign(owner.first);
    hoveredOwner_.second = owner.second;
    mixerInfoTitle_ = mixerTitle;
    hovered_ = target;
    refreshMixerStatus();
    refreshHoveredInfo();
    if (infoText_.isNotEmpty() && commands_.speaks(AppCommands::SpeakInfoText))
        announce(infoText_);
}
void AdiRootComponent::refreshMixerStatus() {
    auto *target = hovered_.getComponent();
    auto *strip = target ? target->findParentComponentOfClass<MixerStrip>() : nullptr;
    const auto text = strip ? strip->statusTextFor(target) : juce::String{};
    if (text == mixerStatusText_) return;
    mixerStatusText_ = text;
    status.repaint();
}
bool AdiRootComponent::hasObjectInfo() const {
    const auto snapshot = current();
    return snapshot && snapshot->objectInfo;
}

bool AdiRootComponent::editObjectInfo(const std::string &kind, std::int64_t id) {
    if (!hasObjectInfo() || !id)
        return false;
    if (submitter_.store().readOnly())
        return fail("This project is read-only. Use Save As to keep your changes.");
    if (!commitInfoText())
        return false;
    if (infoArea_.isEmpty() && !command(AppCommands::ToggleInfoView))
        return false;
    if (infoEditor_.getBounds().isEmpty())
        return fail("Open the Info View to edit Info Text.");
    editedOwner_ = {kind, id};
    const auto snapshot = current();
    const auto &notes = *snapshot->objectInfo;
    const auto found = notes.find(editedOwner_);
    originalInfo_ = found == notes.end() ? juce::String{} : juce::String(found->second);
    infoEditor_.setText(originalInfo_, false);
    infoEditor_.setVisible(true);
    infoEditor_.toFront(true);
    if (infoEditor_.isShowing())
        infoEditor_.grabKeyboardFocus();
    return true;
}

namespace {
// True when it cannot tell, so that a busy file never drops a note.
bool infoOwnerExists(Store &store, const engine::Snapshot::InfoOwner &owner) {
    const std::string table = owner.first == "track" ? "tracks" : owner.first == "clip" ? "clips" :
                              owner.first == "device" ? "devices" : "device_chains";
    try {
        SQLite::Statement row(store.db(), "SELECT 1 FROM " + table + " WHERE id=?");
        row.bind(1, owner.second);
        return row.executeStep();
    } catch (const std::exception &) {
        return true;
    }
}
} // namespace
bool AdiRootComponent::finishObjectInfo(bool commit) {
    auto owner = std::exchange(editedOwner_, engine::Snapshot::InfoOwner{});
    if (!owner.second)
        return true;
    try {
        const auto text = infoEditor_.getText();
        if (commit && text != originalInfo_ &&
            !submitEdits({track_edits_detail::op("info.setText",
                {{"kind", owner.first}, {"id", owner.second}, {"text", text.toStdString()}}, "Edit Info Text")})) {
            if (infoOwnerExists(submitter_.store(), owner)) {
                editedOwner_ = std::move(owner);
                return false;
            }
            // Undo or another edit removed the object while its box was open.
            say("This object no longer exists. Its Info Text was not saved.");
        }
    } catch (...) {
        editedOwner_ = std::move(owner);
        throw;
    }
    infoEditor_.setVisible(false);
    return true;
}

void AdiRootComponent::refreshHoveredInfo() {
    auto *client = dynamic_cast<juce::TooltipClient *>(hovered_.getComponent());
    const auto description = client ? client->getTooltip() : juce::String{};
    infoText_ = mixerInfoTitle_;
    if (description.isNotEmpty())
        infoText_ = (mixerInfoTitle_.isNotEmpty() ? mixerInfoTitle_ : hovered_->getTitle()) + "\n" + description;
    if (const auto snapshot = current(); snapshot && snapshot->objectInfo && hoveredOwner_.second) {
        const auto &notes = *snapshot->objectInfo;
        const auto note = notes.find(hoveredOwner_);
        juce::StringArray lines;
        if (note != notes.end())
            lines.add(juce::String(note->second));
        for (const auto &remark : snapshot->remarks)
            if (remark->targetKind == hoveredOwner_.first && remark->targetId == hoveredOwner_.second &&
                !remark->paramId && !remark->resolved)
                lines.add(juce::String(remark->author) + ": " + juce::String(remark->text));
        if (!lines.isEmpty()) {
            const auto title = mixerInfoTitle_.isNotEmpty() ? mixerInfoTitle_ :
                (hovered_ && hovered_->getTitle().isNotEmpty() ? hovered_->getTitle() : juce::String("Info Text"));
            infoText_ = title + "\n" + lines.joinIntoString("\n\n");
        }
    }
    infoSpectrum.setVisible(!infoArea_.isEmpty() && infoText_.isEmpty());
    dirty_.mark(DirtySet::Content);
}
void AdiRootComponent::refreshMidiControls() {
    // Queries and gesture commits belong on the application timer, outside the allocation-free display frame.
    browser.syncTuning();
    syncMidiMap();
}

void AdiRootComponent::refreshHistoryControls() {
    const bool recordingHeld = recordingHoldsHistory();
    const HistoryControlState state{view_.committedGeneration(), recordingHeld,
                                    !recordingHeld && (editHeld() || infoTextChanged()),
                                    !recordingHeld && pluginEditorStateHeld && pluginEditorStateHeld(),
                                    clipView.hasMarkerDrag()};
    if (historyControlState_ == state)
        return;
    const bool markerChanged = state.markerDrag != (historyControlState_ && historyControlState_->markerDrag);
    historyControlState_ = state;
    const auto present = [&](BarItem &button, bool redo) {
        const auto [title, enabled] = historyCommandInfo(redo);
        button.setEnabled(enabled);
        const auto tip = recordingHeld ? juce::String(kRecordingHistoryMessage)
                         : !redo && state.held && !infoTextChanged() ? juce::String("Undo the pending device edit.")
                         : juce::String(title);
        if (tip != button.getTooltip()) {
            button.setTooltip(tip);
            if (hovered_ == &button)
                refreshHoveredInfo();
        }
    };
    present(transport.undo, false);
    present(transport.redo, true);
    if (markerChanged)
        commands_.manager.commandStatusChanged();
}
std::int64_t AdiRootComponent::timelineTick() const noexcept {
    const auto *tempo = reader_->tempo();
    const double rate = sampleRate_ > 0 ? sampleRate_ : reader_->sampleRate();
    return tempo && rate > 0 ? tempo->secondsToTicks(static_cast<double>(position_) / rate) : 0;
}
bool AdiRootComponent::locate(std::int64_t tick, bool fromInsertMarker) {
    // Landing reads the current cell, not this window's presented frame.
    const auto current = view_.current();
    const double rate = mailbox_.sampleRate() > 0 ? mailbox_.sampleRate() : current->sampleRate;
    if (!current->tempo || !mailbox_.hasRoom())
        return false;
    const auto command = fromInsertMarker ? TransportMailbox::Command::LocateMarker : TransportMailbox::Command::Locate;
    const bool posted = mailbox_.post(command, TransportMailbox::locateSample(*current->tempo, tick, rate));
    return posted;
}
bool AdiRootComponent::playFrom(std::int64_t tick) {
    const bool start = !mailbox_.desiredPlaying();
    if (start && audioPlaybackUnavailable)
        if (const auto why = audioPlaybackUnavailable(); !why.empty())
            return fail(why);
    if (start && mailbox_.playbackBlocked())
        return fail("Wait for the background render before starting playback.");
    if (!mailbox_.hasRoom(start ? 2 : 1))
        return fail("Transport command queue is full");
    const bool requestedRecording = start && recordPending_;
    const bool inputReady = !requestedRecording || prepareArrangementRecording([tick](AdiRootComponent &owner) {
        (void)owner.playFrom(tick);
    });
    if (requestedRecording && recordingPermissionPending_)
        return true;
    if (start) {
        OpRequest request;
        request.opType = "transport.play";
        request.payload = Payload::object();
        if (const auto result = submitter_.submit(std::move(request)); !result)
            return fail(result.error);
    }
    // Scrub playback keeps its explicitly requested position.
    const bool recordingFromHere = requestedRecording && inputReady && beginArrangementRecording(tick, true);
    if (requestedRecording && !recordingFromHere)
        setRecordPending(false);
    if (!locate(tick)) {
        if (recordingFromHere)
            stopRecording();
        return fail("The project has no tempo map to locate in.");
    }
    if (start && !mailbox_.post(TransportMailbox::Command::Play))
        return fail("Playback could not start while the background render is running.");
    if (!requestedRecording || recordingFromHere)
        error_.clear();
    dirty_.mark(DirtySet::Transport | DirtySet::Status);
    return true;
}
bool AdiRootComponent::playOrStopFrom(std::int64_t tick) {
    return mailbox_.desiredPlaying() ? command(AppCommands::Stop) : playFrom(tick);
}
double AdiRootComponent::bpm() const noexcept {
    const auto *tempo = reader_->tempo();
    const double rate = sampleRate_ > 0 ? sampleRate_ : reader_->sampleRate();
    return tempo ? tempo->bpmAt(
                       tempo->secondsToTicks(rate > 0 ? static_cast<double>(position_) / rate : 0))
                 : 120.;
}
int AdiRootComponent::shownPanelWidth(const PanelGeometry &panel) const noexcept {
    const int width = state_.panels.occupied(panel);
    const bool roomForInOut = width >= MixerPanel::kInOutWidth + MixerPanel::kControlsWidth + MixerPanel::kRightStrip;
    return panel.panel == Panel::Mixer && !state_.inOut && roomForInOut ? width - MixerPanel::kInOutWidth : width;
}
void AdiRootComponent::resized() {
    appliedDensity_ = look::densityId();
    const int w = getWidth(), h = getHeight(), gap = look::gap;
    const bool fullMix = state_.mixView && !state_.mixViewDetached;
    const auto &slots = state_.panels.slots();
    const bool browserLeft = slots[0].panel == Panel::Browser;
    const bool browserHidden = slots[browserLeft ? 0 : 1].collapsed;
    // With the Overview hidden the top row under the Control Bar is the beat ruler, whose start (bar 1)
    // the hidden Browser's round button would cover: the button stands in the Control Bar's row then,
    // at its end, and the bar keeps room for it (the director's Mac test of 4 December).
    const bool showInBar = !fullMix && browserHidden && !state_.overview;
    const auto showButton = BrowserPanel::hideButtonArea();
    const int barRoom = showInBar ? showButton.getWidth() + gap : 0;
    transport.setCornerRoom(browserLeft ? barRoom : 0, browserLeft ? 0 : barRoom);
    transport.setBounds(0, 0, w, look::controlBarHeight);
    status.setBounds(0, h - look::statusBarHeight, w, look::statusBarHeight);
    const int top = look::controlBarHeight, bottom = h - look::statusBarHeight;
    const int body = std::max(0, bottom - top);
    const int historyWidth = std::min(w, 320);
    undoHistory.setBounds(w - historyWidth, top, historyWidth, body);
    // The docked Mix View is a workspace switch. The Arrangement retains
    // its geometry and panel preferences while the workspace is hidden.
    mixViewDock_ = {0, top, w, body};
    mixViewArea_ = fullMix ? mixViewDock_ : juce::Rectangle<int>{};
    transport.mix.setToggleState(state_.mixView, juce::dontSendNotification);
    transport.arrangementPage.setToggleState(!state_.mixView, juce::dontSendNotification);
    // Another window or a resize can hide the editor during frame(). Keep a failed
    // draft for reopening and suppress the second commit that focus loss would cause.
    const auto hideInfoEditor = [&]() noexcept {
        if (!infoEditor_.isVisible())
            return;
        try {
            (void)commitInfoText();
        } catch (...) {}
        if (infoEditor_.isVisible()) {
            auto onBlur = std::exchange(infoEditor_.onFocusLost, nullptr);
            try {
                infoEditor_.setVisible(false);
            } catch (...) {}
            infoEditor_.onFocusLost = std::move(onBlur);
        }
    };
    if (fullMix) {
        status.mixerToggle.setToggleState(false, juce::dontSendNotification);
        status.clipToggle.setToggleState(false, juce::dontSendNotification);
        for (auto *child : std::initializer_list<juce::Component*>{
                 &arrangement, &arrangement.overview, &namesBar, &mixer, &browser, &grooves, &browserResizer,
                 &browserShow, &mixerView, &mixerViewResizer, &clipView, &clipResizer, &devices, &dockResizer, &infoSpectrum})
            child->setVisible(false);
        browserArea_ = mixerArea_ = mixerViewArea_ = {};
        clipArea_ = deviceArea_ = infoArea_ = {};
        hideInfoEditor();
        infoEditor_.setBounds({});
        infoSpectrum.setBounds({});
        if (mixViewPanel.getParentComponent() == this) {
            mixViewPanel.setBounds(mixViewArea_);
            if (!mixViewPanel.isVisible() && reader_) mixViewPanel.frame(reader());
            mixViewPanel.setVisible(true);
        }
        dirty_.mark(DirtySet::All);
        return;
    }
    if (mixViewPanel.getParentComponent() == this)
        mixViewPanel.setVisible(false);
    arrangement.setVisible(true);
    // The detail row below the tracks. The Device View grows upward from its floor
    // (ADR-0203 d7), leaving the ruler and a row when there is room.
    // Live 12's Clip View stacks above the Device View (manual 8); the Device View leaves it its
    // floor, and it takes what it asks for while the arrangement keeps its ruler and a row.
    // On short / 300%-scaled windows, keep at least a minimal Arrangement strip above the detail row.
    // A single Device View keeps its usual floor when the ruler fits above it.
    const int arrangementFloor = state_.docked && !state_.clipView
                                     ? std::clamp(body - gap - state_.deviceFloor, 20, 64)
                                     : std::min(body, 64);
    const int detailBudget = std::max(0, body - arrangementFloor - (arrangementFloor > 0 && (state_.docked || state_.clipView) ? gap : 0));
    int dock = 0, clip = 0;
    if (state_.docked && state_.clipView && state_.deviceFloor + kClipViewFloor + gap > detailBudget) {
        const int usable = std::max(0, detailBudget - gap);
        const int floorSum = state_.deviceFloor + kClipViewFloor;
        dock = floorSum > 0 ? usable * state_.deviceFloor / floorSum : 0;
        clip = usable - dock;
    } else {
        const int clipFloor = state_.clipView ? kClipViewFloor + gap : 0;
        dock = state_.docked ? std::min(detailBudget, std::max(state_.deviceFloor,
                                                               std::min(state_.deviceHeight, body - 100 - clipFloor)))
                             : 0;
        const int clipMax = std::max(0, detailBudget - dock - (dock > 0 ? gap : 0));
        const int clipRoom = std::max(0, body - dock - (dock > 0 ? gap : 0));
        clip = state_.clipView
                   ? std::min(clipMax, std::max(kClipViewFloor, std::min(state_.clipViewHeight, clipRoom - 100)))
                   : 0;
    }
    const int detail = dock + clip + (dock > 0 && clip > 0 ? gap : 0);
    const int rowY = bottom - detail;
    // Each panel has Live's dark 4 pt edge, which the root draws; the strip sits inside.
    // Widths belong to panels (ADR-0080 d2). If the window shrinks, share the
    // lost space proportionally above each panel's own minimum; the centre
    // keeps its minimum. Stored preferences survive a temporary resize.
    // Without In/Out, the track controls are narrower by its column, as Live's (§42.1); the
    // stored width is kept for when it comes back. Hidden, the Browser keeps no column: its round
    // button stands over the Arrangement's corner (the director's Mac test of 4 December).
    const auto sideWidth = [&](const PanelGeometry &p) { return shownPanelWidth(p); };
    const auto sideMinimum = [&](const PanelGeometry &p) { return p.collapsed ? 0 : p.minWidth; };
    int left = sideWidth(slots[0]);
    int right = sideWidth(slots[1]);
    const int leftMin = sideMinimum(slots[0]);
    const int rightMin = sideMinimum(slots[1]);
    const int available = std::max(0, w - state_.panels.arrangementMinWidth());
    if (left + right > available) {
        const int sideBudget = std::max(0, w - 2 * gap);
        if (leftMin + rightMin > sideBudget) {
            const int minSum = leftMin + rightMin;
            left = minSum > 0 ? static_cast<int>(static_cast<double>(sideBudget) * leftMin / minSum) : 0;
            right = sideBudget - left;
        } else {
            const int extra = std::max(0, available - leftMin - rightMin);
            const int wanted = left + right - leftMin - rightMin;
            const int leftExtra =
                wanted > 0 ? static_cast<int>(static_cast<double>(extra) * (left - leftMin) / wanted)
                           : 0;
            left = leftMin + leftExtra;
            right = rightMin + extra - leftExtra;
        }
    }
    const int mid = std::max(0, rowY - gap - top);
    const int bw = browserLeft ? left : right;
    // The Browser column spans the working area. Info takes its width and sits at its foot.
    browserArea_ = !browserHidden && bw > gap
                       ? juce::Rectangle<int>(browserLeft ? gap : w - right, top, bw - gap, body)
                       : juce::Rectangle<int>{};
    // Where the Browser's round button stands when it is shown (BrowserPanel::hideButtonArea), at the
    // top row's corner under the Control Bar, it stands while the Browser is hidden; on the right, at
    // the window's right edge. With the Overview hidden, in the Control Bar's row above, level with
    // its fields.
    const int showY = showInBar ? (look::controlBarHeight - showButton.getHeight()) / 2 : top;
    browserShow.setBounds(browserHidden ? showButton + juce::Point<int>(browserLeft ? gap : w - gap - showButton.getWidth(), showY)
                                        : juce::Rectangle<int>{});
    browserShow.setVisible(browserHidden);
    if (browserHidden)
        browserShow.toFront(false); // over the Arrangement's corner
    infoArea_ = {};
    if (infoShown_ && !browserArea_.isEmpty()) {
        // Keep the Browser's search and preview bars usable in a short window.
        const int browserBars = 2 * BrowserPanel::kBarHeight + look::border;
        const int infoHeight = std::min(state_.deviceFloor, std::max(0, body - browserBars - gap));
        if (infoHeight > 0) {
            infoArea_ = browserArea_.removeFromBottom(infoHeight);
            browserArea_.setHeight(browserArea_.getHeight() - gap);
        }
    }
    infoEditor_.setBounds(infoArea_.reduced(look::border));
    infoSpectrum.setBounds(infoArea_.reduced(look::border));
    if (infoEditor_.getBounds().isEmpty()) {
        hideInfoEditor();
        infoSpectrum.setVisible(false);
    } else if (editedOwner_.second != 0 && !infoEditor_.isVisible()) {
        infoEditor_.setVisible(true);
    }
    const int browserColumn = browserHidden ? 0 : bw;
    const int detailX = browserLeft ? gap + browserColumn : gap;
    const int detailWidth = std::max(0, w - browserColumn - 2 * gap);
    clipArea_ = clip > 0 ? juce::Rectangle<int>(detailX, rowY, detailWidth, clip) : juce::Rectangle<int>{};
    deviceArea_ = dock > 0 ? juce::Rectangle<int>(detailX, bottom - dock, detailWidth, dock)
                           : juce::Rectangle<int>{};
    // The mixer's columns sit against the arrangement, inside its frame, as Live's
    // track headers do; the browser stands apart, a gap away. Swapped, the track names lead,
    // then the track controls, then the clips, as Bitwig and Cubase have them (the
    // director's ruling of 28 October 2026 on ADR-0080): the controls sit in a gap the
    // arrangement leaves between its names and its lanes.
    const int rawMw = browserLeft ? right : left;
    // The track controls take the panel's whole width: the strip that ran down its outer edge, empty
    // but for Auto-zoom, is gone, and Auto-zoom stands beside H and W on the bar over the track
    // names (the director's Mac test of 4 December).
    const int namesW =
        browserLeft ? 0 : ArrangementView::headerWidth(std::max(0, w - right - gap - gap - rawMw));
    const int maxSwappedMw =
        browserLeft ? rawMw
                    : std::max(0, (browserArea_.isEmpty() ? w - gap : browserArea_.getX() - gap) - (gap + namesW));
    const int mw = std::min(rawMw, maxSwappedMw);
    mixerArea_ = mw > 0 ? juce::Rectangle<int>(browserLeft ? w - right - gap : gap + namesW, top, mw, mid)
                        : juce::Rectangle<int>();
    mixer.setVisible(!mixerArea_.isEmpty());
    mixer.setBounds(mixerArea_);
    browser.setVisible(!browserArea_.isEmpty());
    auto browserBounds = browserArea_;
    const bool poolShown = grooves.open && !browserBounds.isEmpty();
    grooves.setVisible(poolShown);
    if (poolShown)
        grooves.setBounds(browserBounds.removeFromBottom(std::min(186,browserBounds.getHeight()/2)));
    browser.setBounds(browserBounds);
    if (midiMapMode())
        syncMidiMap();
    const int browserEdge = browserLeft ? browserArea_.getRight() : browserArea_.getX();
    browserResizer.setBounds(browserEdge - gap / 2, top, gap, body);
    browserResizer.setVisible(!browserArea_.isEmpty());
    leftWidth_ = left;
    rightWidth_ = right;
    // The arrangement fills what the side panels leave, between the browser's gap and
    // the mixer's columns.
    const int centreX = browserLeft ? left + gap : gap;
    const int centreW = std::max(0, w - right - gap - centreX);
    // Where the lanes' column starts: the arrangement's left edge, or past the names and the
    // track controls when swapped.
    const int lanesX = browserLeft ? centreX : centreX + namesW + mw;
    const int lanesW = std::max(0, centreX + centreW - lanesX);
    arrangement.setNamesFirst(!browserLeft, mw);
    // Live's Mixer View sits at the foot of the arrangement, its full width (§18.1); swapped,
    // under the lanes.
    const int mvh = state_.mixerView
                        ? std::clamp(state_.mixerViewHeight, WindowState::kMixerViewMinimum,
                                     std::max(WindowState::kMixerViewMinimum, mid - arrangement.topHeight() - 64))
                        : 0;
    mixerViewArea_ = mvh > 0 && mid > mvh
                         ? juce::Rectangle<int>(browserLeft ? centreX : lanesX, top + mid - mvh,
                                                browserLeft ? centreW : lanesW, mvh)
                         : juce::Rectangle<int>();
    mixerView.setVisible(!mixerViewArea_.isEmpty());
    mixerViewResizer.setVisible(!mixerViewArea_.isEmpty());
    mixerView.setBounds(mixerViewArea_.withTrimmedTop(1));
    mixerViewResizer.setBounds(mixerViewArea_.getX(), mixerViewArea_.getY() - 3,
                               mixerViewArea_.getWidth(), 6);
    status.mixerToggle.setToggleState(state_.mixerView, juce::dontSendNotification);
    namesBar.flip.setToggleState(!browserLeft, juce::dontSendNotification);
    namesBar.autoZoom.setToggleState(state_.autoZoom, juce::dontSendNotification);
    namesBar.inOut.setToggleState(state_.inOut, juce::dontSendNotification);
    namesBar.sends.setToggleState(state_.mixerSends, juce::dontSendNotification);
    namesBar.mixer.setToggleState(state_.trackMixer, juce::dontSendNotification);
    namesBar.returns.setToggleState(!state_.hideReturns, juce::dontSendNotification);
    namesBar.delay.setToggleState(state_.trackOptions, juce::dontSendNotification);
    arrangement.setBounds(centreX, top, centreW, mid - mixerViewArea_.getHeight());
    // The bar over the track names and their controls, level with the beat ruler (the Arrangement
    // sheet).
    {
        const auto names = arrangement.headers.getBounds() + arrangement.getPosition();
        auto span = names.getHorizontalRange();
        if (!mixerArea_.isEmpty())
            span = span.getUnionWith(mixerArea_.getHorizontalRange());
        const int barY = top + arrangement.overviewHeight();
        // The sheet's row, 26 high: it ends above Set, which stands at the ruler's foot.
        namesBar.setBounds(span.getStart(), barY, span.getLength(), ArrangementView::kRulerHeight - 3);
    }
    namesBar.setVisible(namesBar.getWidth() > 0);
    // The Overview runs from the lanes' left edge to Live's H and W buttons, beside the Browser's
    // round button when the hidden Browser leaves it over the Arrangement's corner.
    int overviewX = lanesX + ArrangementView::kLeftMargin;
    int overviewRight = arrangement.getX() + arrangement.canvas.getRight() - 4;
    if (browserHidden && browserLeft)
        overviewX = std::max(overviewX, browserShow.getRight() + ArrangementView::kLeftMargin);
    else if (browserHidden)
        overviewRight = std::min(overviewRight, browserShow.getX() - ArrangementView::kLeftMargin);
    arrangement.overview.setBounds(overviewX, top + 4, std::max(0, overviewRight - overviewX),
                                   ArrangementView::kOverviewHeight - 4);
    arrangement.overview.setVisible(state_.overview);
    devices.setVisible(!deviceArea_.isEmpty());
    dockResizer.setVisible(!deviceArea_.isEmpty());
    devices.setBounds(deviceArea_.reduced(look::border));
    dockResizer.setBounds(deviceArea_.getX(), deviceArea_.getY() - 3, deviceArea_.getWidth(), 6);
    dockResizer.toFront(false);
    clipView.setVisible(!clipArea_.isEmpty());
    clipView.setBounds(clipArea_.reduced(look::border));
    // With the Clip View and the Device View both closed, the edge stays in the gap at the
    // Arrangement's foot, where a double-click opens them again; it is no handle to drag there.
    const bool detailClosed = !state_.clipView && !state_.docked;
    clipResizer.setVisible(!clipArea_.isEmpty() || detailClosed);
    clipResizer.setMouseCursor(detailClosed ? juce::MouseCursor::NormalCursor : juce::MouseCursor::UpDownResizeCursor);
    if (detailClosed)
        clipResizer.setBounds(detailX, bottom - gap / 2 - 3, detailWidth, 6);
    else
        clipResizer.setBounds(clipArea_.getX(), clipArea_.getY() - 3, clipArea_.getWidth(), 6);
    clipResizer.toFront(false);
    status.clipToggle.setToggleState(state_.clipView, juce::dontSendNotification);
    dirty_.mark(DirtySet::All);
}
void AdiRootComponent::paint(juce::Graphics &g) {
    g.fillAll(look::frame);
    // Live's panels have a dark 4 pt edge with rounded corners.
    auto panel = [&g](juce::Rectangle<int> r) {
        g.setColour(look::band);
        g.fillRoundedRectangle(r.toFloat(), look::radiusControl);
    };
    if (!deviceArea_.isEmpty())
        panel(deviceArea_);
    if (!clipArea_.isEmpty())
        panel(clipArea_);
    // Live's Info View: a title bar with the element's name, its description below.
    if (!infoArea_.isEmpty()) {
        panel(infoArea_);
        if (infoText_.isEmpty())
            return;
        const auto inner = infoArea_.reduced(look::border);
        g.setColour(look::panel);
        g.fillRect(inner);
        const auto titleBar = inner.withHeight(17);
        g.setColour(look::field);
        g.fillRect(titleBar);
        const int split = infoText_.indexOfChar('\n');
        const auto title = split < 0 ? infoText_ : infoText_.substring(0, split);
        const auto body = split < 0 ? juce::String() : infoText_.substring(split + 1);
        g.setColour(look::text);
        g.setFont(look::font(look::fontField, true));
        g.drawText(title, titleBar.reduced(5, 0), juce::Justification::centredLeft);
        // Live's body text: small, on a 15 pt line.
        juce::AttributedString words(body);
        words.setFont(look::font(look::fontLabel));
        words.setColour(look::text);
        words.setLineSpacing(2.5f);
        juce::TextLayout layout;
        layout.createLayout(words, static_cast<float>(inner.getWidth() - 10));
        // A description longer than the panel is cut at its foot, as Live's; it never spills
        // onto the panel's edge below (each platform's fonts wrap it differently).
        juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(inner);
        layout.draw(g, inner.withTrimmedTop(20).reduced(5, 2).toFloat());
    }
}
void AdiRootComponent::applyInfoAnalyserMode() {
    using Mode = SharedSpectrumView::Mode;
    using Scale = SharedSpectrumView::SpectrumScale;
    switch (state_.infoAnalyserMode) {
    case InfoAnalyserMode::Spectrogram:
        infoSpectrum.setMode(Mode::Spectrogram);
        break;
    case InfoAnalyserMode::FilledSpectrum:
        infoSpectrum.setMode(Mode::FilledSpectrum);
        break;
    case InfoAnalyserMode::LineSpectrum:
        infoSpectrum.setSpectrumScale(Scale::Device);
        infoSpectrum.setMode(Mode::Spectrum);
        break;
    case InfoAnalyserMode::ClassicScope:
        infoSpectrum.setMode(Mode::ClassicScope);
        break;
    }
}
void AdiRootComponent::mouseDown(const juce::MouseEvent &e) {
    const bool inInfo = infoArea_.contains(e.getPosition());
    infoPressed_ = inInfo && e.mods.isLeftButtonDown() && !e.mods.isPopupMenu();
    if (inInfo && e.getNumberOfClicks() > 1)
        infoResetDue_.reset(); // the second press of a double-click: its first click resets nothing
    if (!inInfo || !e.mods.isPopupMenu()) return;
    juce::PopupMenu menu;
    constexpr std::array choices{
        std::pair{InfoAnalyserMode::Spectrogram, "Spectrogram"},
        std::pair{InfoAnalyserMode::FilledSpectrum, "Filled Spectrum"},
        std::pair{InfoAnalyserMode::LineSpectrum, "Line Spectrum"},
        std::pair{InfoAnalyserMode::ClassicScope, "Classic Scope"}};
    const SafePointer<AdiRootComponent> safe(this);
    for (const auto &[mode, name] : choices)
        menu.addItem(name, true, state_.infoAnalyserMode == mode, [safe, mode = mode] { // a named copy: Clang 14 captures no structured binding
            if (!safe || safe->state_.infoAnalyserMode == mode) return;
            const auto previous = std::exchange(safe->state_.infoAnalyserMode, mode);
            if (!safe->persist()) {
                safe->state_.infoAnalyserMode = previous;
                safe->fail(safe->error_);
                return;
            }
            safe->applyInfoAnalyserMode();
        });
    if (onInfoMenu) {
        onInfoMenu(menu);
        return;
    }
    const auto where = e.getScreenPosition();
    menu.showMenuAsync(juce::PopupMenu::Options{}.withTargetScreenArea(
        juce::Rectangle<int>(where.x, where.y, 1, 1)));
}
void AdiRootComponent::mouseDrag(const juce::MouseEvent &e) {
    if (infoPressed_ && movedPastSlop(e))
        infoPressed_ = false;
}
void AdiRootComponent::mouseUp(const juce::MouseEvent &e) {
    // The director's Mac test of 4 December: one click on the Info box no longer opens the Mix View's
    // Analysis tab (a double-click does); it starts the box's picture again: its history (the
    // spectrogram's columns, the filled spectrum's held maximum, the scope's capture), the pointer's
    // reading, and a freeze. Its renderer, scale, palette and slope are settings and stay.
    // The reset waits until a second press could no longer make this click a double-click's first.
    if (std::exchange(infoPressed_, false) && infoArea_.contains(e.getPosition()) && !movedPastSlop(e) &&
        e.getNumberOfClicks() == 1)
        infoResetDue_ = e.mouseDownTime + juce::RelativeTime::milliseconds(juce::MouseEvent::getDoubleClickTimeout());
}
void AdiRootComponent::mouseDoubleClick(const juce::MouseEvent &e) {
    if (!infoArea_.contains(e.getPosition()) || e.mods.isPopupMenu())
        return;
    infoResetDue_.reset();
    const juce::Component::SafePointer<AdiRootComponent> owner(this);
    if ((!pluginHost || !pluginHost->openAnalysers()) && owner)
        owner->say("The Analysers window could not be opened.");
}
void AdiRootComponent::resetInfoAnalyser() {
    infoSpectrum.freeze(false);
    infoSpectrum.clear();
}
bool AdiRootComponent::keyboardMovedFocus() {
    if (!std::exchange(keyboardFocusMark_, true))
        repaint();
    return true;
}
void AdiRootComponent::FocusMarkClicks::mouseDown(const juce::MouseEvent &) {
    if (std::exchange(root.keyboardFocusMark_, false))
        root.repaint();
}
void AdiRootComponent::paintOverChildren(juce::Graphics &g) {
    // Only when the keyboard moved the focus: a click gives a panel the focus too, and then no
    // mark shows (Live 12 draws none).
    const auto *focused = juce::Component::getCurrentlyFocusedComponent();
    if (!keyboardFocusMark_ || !focused || !isParentOf(focused))
        return;
    const auto containsFocus = [focused](const juce::Component &panel) {
        return panel.isVisible() && (&panel == focused || panel.isParentOf(focused));
    };
    const juce::Component *owner = nullptr;
    if (containsFocus(arrangement.overview) || containsFocus(namesBar))
        owner = &arrangement;
    else
        for (const auto *panel : std::array<const juce::Component *, 8>{
                 &transport, &browser, &arrangement, &mixer, &mixerView, &devices, &clipView, &mixViewPanel})
            if (containsFocus(*panel)) {
                owner = panel;
                break;
            }
    if (owner && owner->getWidth() > 8) {
        g.setColour(look::focus);
        g.fillRect(owner->getX() + 4, owner->getY() + 1, std::min(32, owner->getWidth() - 8), 2);
    }
}
bool AdiRootComponent::keyPressed(const juce::KeyPress &key) {
    if (!isEnabled())
        return true;
    if (midiMapMode() && midiMapKey(key))
        return true;
    if (key == juce::KeyPress(juce::KeyPress::escapeKey) && clipView.cancelMarkerDrag())
        return true;
    // SC-377: Esc stops a drop whose files are still being read.
    if (capturing_ && key == juce::KeyPress(juce::KeyPress::escapeKey) && cancelCapture) {
        cancelCapture();
        return true;
    }
    // With Use Tab Key to Move Focus off, Shift+Tab switches the Detail View.
    // Tab's Arrangement/Session switch waits for Session View.
    const auto mods = key.getModifiers();
    const bool plainTab = key.getKeyCode() == juce::KeyPress::tabKey && !mods.isCommandDown() &&
                          !mods.isCtrlDown() && !mods.isAltDown();
    if (plainTab && !commands_.tabMovesFocus()) {
        if (mods.isShiftDown())
            commands_.key(key, *this);
        return true;
    }
    if (plainTab && arrangement.moveTabFocus(mods.isShiftDown(), commands_.wrapTabNavigation()))
        return true;
    // With Wrap Tab Navigation off, Tab stops at the area's last control (Shift+Tab at its
    // first) instead of going round to the other end.
    if (plainTab && !commands_.wrapTabNavigation())
        if (auto *focused = juce::Component::getCurrentlyFocusedComponent();
            focused != nullptr && isParentOf(focused))
            if (auto traverser = focused->createKeyboardFocusTraverser())
                if ((mods.isShiftDown() ? traverser->getPreviousComponent(focused)
                                        : traverser->getNextComponent(focused)) == nullptr)
                    return true;
    // Tab and Shift+Tab move the focus from here on (JUCE's traverser): the panel mark shows.
    if (plainTab)
        keyboardMovedFocus();
    return commands_.key(key, *this);
}
namespace {
bool wantsTextInput(juce::Component *focused) {
    const auto *target = dynamic_cast<juce::TextInputTarget *>(focused);
    return target != nullptr && target->isTextInputActive();
}
bool canUseComputerMidiKeys() {
    return !wantsTextInput(juce::Component::getCurrentlyFocusedComponent()) &&
           juce::Component::getCurrentlyModalComponent() == nullptr;
}
} // namespace
bool AdiRootComponent::playComputerMidiKey(const juce::KeyPress &key) {
    if (!computerMidiEnabled_ || key.getModifiers().isAnyModifierKeyDown() || !canUseComputerMidiKeys())
        return false;
    const int physical = computerMidiKeyCode(key);
    if (!computerMidi_.press(physical, [this](const engine::Event &event) {
            if (sendComputerMidi)
                sendComputerMidi(event);
        }, key.getKeyCode()))
        return false;
    switch (std::tolower(static_cast<unsigned char>(physical))) {
    case 'z':
    case 'x':
        say("Computer Keyboard: Your current octave is " + noteName(computerMidi_.baseNote()) + " to " +
            noteName(computerMidi_.baseNote() + 14) + ".");
        break;
    case 'c':
    case 'v':
        say("Computer Keyboard: Your current velocity is " + std::to_string(computerMidi_.velocity()) + ".");
        break;
    }
    return true;
}
juce::KeyPress AdiRootComponent::computerMidiShortcut(const juce::KeyPress &key) const {
    if (computerMidiEnabled_ && key.getModifiers().getRawFlags() == juce::ModifierKeys::shiftModifier &&
        canUseComputerMidiKeys()) {
        const auto *mappings = commands_.manager.getKeyMappings();
        const auto resolved = nonLatinShortcutFallback(key);
        if (mappings->findCommandForKeyPress(key) == 0 &&
            (resolved == key || mappings->findCommandForKeyPress(resolved) == 0))
            return computerMidiShiftedKey(key, computerMidiKeyCode(key));
    }
    return key;
}
bool AdiRootComponent::pressComputerMidiToggle(int key) {
    if (!canUseComputerMidiKeys())
        return false;
    if (computerMidiToggleKey_ && shortcutKeyDown(input, *computerMidiToggleKey_))
        return true;
    computerMidiToggleKey_ = key;
    return command(AppCommands::ComputerMidiKeyboard);
}
void AdiRootComponent::releaseComputerMidiKeys() {
    computerMidi_.releaseAll([this](const engine::Event &event) {
        if (sendComputerMidi)
            sendComputerMidi(event);
    });
}
void AdiRootComponent::announce(const juce::String &words) {
    lastAnnouncement = words;
    if (words.isNotEmpty())
        juce::AccessibilityHandler::postAnnouncement(words, juce::AccessibilityHandler::AnnouncementPriority::medium);
}
void AdiRootComponent::announceLimits(juce::Slider &slider) {
    if (!isParentOf(&slider)) return;
    juce::StringArray words;
    if (commands_.speaks(AppCommands::SpeakParameterStates)) {
        words.add(slider.getTextFromValue(slider.getValue()));
        if (const auto *strip = slider.findParentComponentOfClass<MixerStrip>()) {
            const auto automation = strip->automation(slider);
            if (automation == MixerStrip::Automation::Followed) words.add("automated");
            if (automation == MixerStrip::Automation::Overridden) words.add("automation overridden");
        }
    }
    if (commands_.speaks(AppCommands::SpeakLimits))
        words.add("Minimum " + slider.getTextFromValue(slider.getMinimum()) + ", maximum " +
                  slider.getTextFromValue(slider.getMaximum()));
    if (!words.isEmpty()) announce(words.joinIntoString(", "));
}
void AdiRootComponent::globalFocusChanged(juce::Component *focused) {
    if (auto *slider = dynamic_cast<juce::Slider *>(focused))
        announceLimits(*slider);
    // Esc brings the keyboard to the selected track's title (the titles' own keyboard-only frame).
    if (arrangement.headers.keyboardFocus_ && arrangement.headers.hasKeyboardFocus(false))
        keyboardFocusMark_ = true;
    repaint();
    if (focused != nullptr && (focused == this || isParentOf(focused)) && !wantsTextInput(focused))
        return;
    releaseComputerMidiKeys();
    computerMidiToggleKey_.reset();
    tapKey_.reset();
}
void AdiRootComponent::resizeMixerView(int height) {
    const int body = getHeight() - look::controlBarHeight - look::statusBarHeight - deviceArea_.getHeight();
    state_.mixerViewHeight =
        std::clamp(height, WindowState::kMixerViewMinimum,
                   std::max(WindowState::kMixerViewMinimum, body - arrangement.topHeight() - state_.laneHeight));
    resized();
}
void AdiRootComponent::resizeClipView(int height) {
    state_.clipViewHeight = std::clamp(height, kClipViewFloor, 4000);
    resized();
}
bool AdiRootComponent::noteEditorShown() const { return clipView.isVisible() && clipView.midi() && !clipView.envelopesShown() && clipView.details() != nullptr; }
bool AdiRootComponent::noteEditorHasContext() const { return noteEditorShown() && clipView.notes.hasContext(); }
void AdiRootComponent::toggleClipViewFull() {
    if (!clipView.isVisible())
        return;
    if (clipViewRestore_ > 0) {
        resizeClipView(std::exchange(clipViewRestore_, 0));
        return;
    }
    clipViewRestore_ = state_.clipViewHeight;
    resizeClipView(4000);
}
void AdiRootComponent::resizeDevices(int height) {
    const int ceiling = getHeight() - look::controlBarHeight - look::statusBarHeight - look::gap -
                        arrangement.topHeight() - state_.laneHeight;
    state_.setDeviceHeight(std::min(height, ceiling));
    resized();
}
void AdiRootComponent::resizeBrowser(int width) {
    auto &panels = state_.panels;
    const auto &browserPanel = *panels.find(Panel::Browser);
    const auto &mixerPanel = *panels.find(Panel::Mixer);
    // The mixer keeps its own preference. Account for the hidden In/Out column
    // and the two gutters when enforcing the arrangement's minimum.
    const int hiddenMixerWidth = panels.occupied(mixerPanel) - shownPanelWidth(mixerPanel);
    const int available = getWidth() - 2 * look::gap + hiddenMixerWidth;
    const int maximum = available - panels.arrangementMinWidth() - panels.occupied(mixerPanel);
    if (browserPanel.collapsed || maximum < browserPanel.minWidth) return;
    width = std::clamp(width, browserPanel.minWidth, maximum);
    if (width != browserPanel.width && !panels.setWidth(Panel::Browser, width, available))
        resized();
}
bool AdiRootComponent::persist() {
    return saveView(saidSinceViewSave_);
}
bool AdiRootComponent::saveView(bool keepStatus) {
    persistDeferred_ = false;
    persistFirst_.reset();
    persistDue_.reset();
    if (editStore().schemaMajor() > kSchemaMajor)
        return true; // Keep view changes for this window without writing the newer project.
    // SC-699: what a gesture said stays in the Status Bar through the saves of that gesture, such as the
    // one view.changed() makes. A save in a later gesture clears it, as does this save's own old failure.
    std::string error;
    if (persistence_.save(window_, state_, error)) {
        if (!error_.empty() && (!keepStatus || error_ == viewSaveError_)) {
            error_.clear();
            dirty_.mark(DirtySet::Status);
        }
        viewSaveError_.clear();
        return true;
    }
    viewSaveError_ = error;
    say(std::move(error));
    saidSinceViewSave_ = false;
    return false;
}
void AdiRootComponent::deferPersist(bool waitForEnd) noexcept {
    // SC-699: several drag events can request the same save on release.
    const bool continuingDrag = waitForEnd && persistDeferred_ && !persistDue_;
    if (!continuingDrag)
        keepStatusOnFlush_ = saidSinceViewSave_;
    persistDeferred_ = true;
    if (waitForEnd) {
        persistFirst_.reset();
        persistDue_.reset();
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!persistFirst_)
        persistFirst_ = now;
    persistDue_ = std::min(now + std::chrono::milliseconds(250),
                           *persistFirst_ + std::chrono::milliseconds(500));
}
bool AdiRootComponent::flushPersist() {
    if (!persistDeferred_)
        return true;
    return saveView(keepStatusOnFlush_);
}
juce::PopupMenu AdiRootComponent::mixerOptionsMenu(bool viewMenu) {
    // Live 12's order (manual 18.1, the Mixer View Control's options menu). Volume always shows in
    // ADI; Track Options is the Mixer View's Track Delay section (manual 18.7); Performance Impact (18.9)
    // follows the crossfader. The View menu's Mixer Controls submenu (manual 6.1,
    // its figure) draws a separator after Volume too; the Mixer View Control's own menu (18.1, its
    // figure) only the one before Return Tracks.
    commands_.activate(*this);
    juce::PopupMenu menu;
    menu.addCommandItem(&commands_.manager, AppCommands::ToggleMixerInOut, "In/Out");
    menu.addCommandItem(&commands_.manager, AppCommands::ToggleMixerSends, "Sends");
    menu.addItem(juce::PopupMenu::Item("Volume (always shown)").setTicked(true).setEnabled(false));
    if (viewMenu)
        menu.addSeparator();
    menu.addCommandItem(&commands_.manager, AppCommands::ToggleMixerTrackOptions, "Track Options");
    menu.addItem(juce::PopupMenu::Item("Crossfader (requires Session View)").setEnabled(false));
    menu.addCommandItem(&commands_.manager, AppCommands::TogglePerformanceImpact);
    menu.addSeparator();
    menu.addCommandItem(&commands_.manager, AppCommands::ToggleReturnTracks);
    return menu;
}
juce::PopupMenu AdiRootComponent::trackControlsMenu() {
    commands_.activate(*this);
    juce::PopupMenu menu;
    menu.addCommandItem(&commands_.manager, AppCommands::ToggleInOut);
    menu.addCommandItem(&commands_.manager, AppCommands::ToggleTrackMixer, "Volume");
    menu.addCommandItem(&commands_.manager, AppCommands::ToggleTrackOptions);
    menu.addCommandItem(&commands_.manager, AppCommands::ToggleReturnTracks);
    return menu;
}
void AdiRootComponent::setMixProvider(const MixViewProvider &provider) {
    mixProvider_ = &provider;
    arrangement.applyView();
    arrangement.firstShownIfHidden();
    dirty_.mark(DirtySet::All);
}
std::int64_t AdiRootComponent::referenceTrack() const noexcept { return referenceTrack(reader()); }
void AdiRootComponent::addReferenceCommand(juce::PopupMenu &menu, int command) {
    const bool assigned = referenceTrack() != 0;
    juce::String label;
    if (command == AppCommands::PlayReference)
        label = assigned ? "Play Reference (no monitor connection)" : "Play Reference (no track assigned)";
    else if (!assigned)
        label = "Reference Track (no track assigned)";
    menu.addCommandItem(&commands_.manager, command, std::move(label));
}
std::int64_t AdiRootComponent::referenceTrack(const SnapshotReader &snapshot) const noexcept {
    const auto provided = mixProvider_->reference(snapshot.tracks());
    if (provided != 0 && snapshot.findTrack(provided)) return provided;
    if (const auto *current = snapshot.get(); current && snapshot.findTrack(current->cue.projectReferenceTrack))
        return current->cue.projectReferenceTrack;
    return 0;
}
bool AdiRootComponent::keyStateChanged(bool isKeyDown) {
    const auto now = input.ms();
    if (tapKey_ && !shortcutKeyDown(input, *tapKey_))
        tapKey_.reset();
    if (computerMidiToggleKey_ && !shortcutKeyDown(input, *computerMidiToggleKey_))
        computerMidiToggleKey_.reset();
    const bool releasedMidi = computerMidiEnabled_ && computerMidi_.releaseUp(
        [this](int letter, int keyCode) {
            return computerMidiKeyDown(input, letter) || (keyCode != letter && shortcutKeyDown(input, keyCode));
        },
        [this](const engine::Event &event) { if (sendComputerMidi) sendComputerMidi(event); });
    // A latching key let go: after a hold, the window goes back (Live 42.25).
    bool handled = releasedMidi;
    if (latch_.held() && !shortcutKeyDown(input, latch_.key()))
        handled = latchKey(0, latch_.key(), false, now) || handled;
    return handled || juce::Component::keyStateChanged(isKeyDown);
}
bool AdiRootComponent::latches(int command) noexcept {
    return command == AppCommands::SoloSelected || command == AppCommands::ZoomToSelection ||
           command == AppCommands::AutomationMode || command == AppCommands::DrawMode ||
           (command >= AppCommands::ActivateTrack1 && command <= AppCommands::ActivateTrack8);
}
bool AdiRootComponent::latchKey(int id, int keyCode, bool down, std::int64_t nowMs) {
    if (down) {
        // The first press acts; a repeat while the key is held does nothing.
        if (!latch_.press(keyCode, id, nowMs))
            return true;
        if (id == AppCommands::AutomationMode) {
            automationBeforeLatch_ = automationMode_;
            return command(id);
        }
        if (id == AppCommands::DrawMode) {
            drawBeforeLatch_ = drawMode();
            trimBeforeDrawLatch_ = clipView.notes.trimMode();
            return command(id);
        }
        const auto before = submitter_.nextUndo();
        const bool done = command(id);
        if (const auto after = submitter_.nextUndo(); after && (!before || after->txnId != before->txnId))
            latch_.made(after->txnId);
        return done;
    }
    const auto back = latch_.release(keyCode, nowMs);
    if (!back)
        return false;
    if (back->command == AppCommands::ZoomToSelection)
        return command(AppCommands::ZoomBack);
    if (back->command == AppCommands::AutomationMode) {
        setAutomationMode(automationBeforeLatch_);
        return true;
    }
    if (back->command == AppCommands::DrawMode) {
        clipView.notes.setDrawMode(drawBeforeLatch_);
        if (trimBeforeDrawLatch_)
            clipView.notes.setTrimMode(true);
        return true;
    }
    // Only the step the press made, while it is still the latest: an edit since then stays, and so
    // does what the press made under it. Going back pauses no Follow, as an undo from the menu does.
    // A knob edit still held commits first (DF-W29), so the check sees the step that is latest.
    if (!settleHeldEdits())
        return false;
    const auto last = submitter_.nextUndo();
    if (back->step == 0 || !last || last->txnId != back->step)
        return false;
    return takeBackOwnStep(back->step);
}
bool AdiRootComponent::takeBackOwnStep(std::int64_t expectedTxn) {
    if (!isEnabled() || expectedTxn == 0)
        return false;
    const auto result = submitter_.takeBackStep(expectedTxn);
    if (!result.ok)
        return false;
    if (afterEdit)
        afterEdit();
    commands_.manager.commandStatusChanged();
    dirty_.mark(DirtySet::All);
    return true;
}
std::int64_t AdiRootComponent::analysisTrack(bool selected) const noexcept {
    return analysisTrack(reader(), selected);
}
std::int64_t AdiRootComponent::analysisTrack(const SnapshotReader &snapshot, bool selected) const noexcept {
    if (selected) {
        // A detached window can advance while the main window's clock is suspended. Its
        // source follows the session's newer selection and its own current project snapshot.
        const auto id = selectionGeneration_ != session_.generation() ? session_.selection().track
                                                                     : arrangement.geometry.selection.track;
        if (id != 0 && snapshot.findTrack(id)) return id;
        return 0;
    }
    for (const auto &track : snapshot.tracks())
        if (track->kind == "master") return track->id;
    return 0;
}
bool AdiRootComponent::setMixView(bool open, bool detached) {
    if (open && !detached && !commitInfoText())
        return false;
    const bool wasOpen = state_.mixView, wasDetached = state_.mixViewDetached;
    const int oldTab = state_.mixViewTab;
    const auto focusMembers = open && !wasOpen ? MixFocus::soloedChannels(SnapshotReader(current()))
                                               : std::vector<std::int64_t>{};
    if (open && !wasOpen)
        state_.mixViewTab = static_cast<int>(focusMembers.size() >= 2 ? MixViewPanel::Tab::Focus : MixViewPanel::Tab::Stack);
    state_.mixView = open;
    state_.mixViewDetached = detached;
    if (!persist()) {
        state_.mixView = wasOpen;
        state_.mixViewDetached = wasDetached;
        state_.mixViewTab = oldTab;
        return fail(error_);
    }
    const juce::Component::SafePointer<AdiRootComponent> alive(this);
    if (open && !wasOpen) mixViewPanel.focusPage.setMembers(focusMembers);
    if (!alive) return false;
    mixViewPanel.focusPage.suspend(!open);
    if (!alive) return false;
    if (wasOpen != open) mixViewPanel.mainMeter.suspend(!open);
    if (!alive) return false;
    if (wasOpen != open || wasDetached != detached) {
        mixViewPanel.song.cancelSeek();
        mixViewPanel.stack.cancelInteractions(); devices.cancelFunctionInteractions();
    }
    if (open && !detached) {
        if (!alive) return false;
        arrangement.clearHiddenTakeState();
        if (!alive) return false;
    }
    mixViewPanel.stack.suspendParameters(!open || (!detached && devices.parametersSuspended()));
    if (!open && pluginHost != nullptr && pluginHost->content("Mix View") == &mixViewPanel)
        pluginHost->requestClose("Mix View");
    if (!alive) return false;
    resized();
    return true;
}
bool AdiRootComponent::chooseMixViewTab(int tab) {
    const int was = state_.mixViewTab;
    state_.mixViewTab = std::clamp(tab, 0, MixViewPanel::kTabCount - 1);
    if (!persist()) {
        state_.mixViewTab = was;
        return fail(error_);
    }
    const juce::Component::SafePointer<AdiRootComponent> alive(this);
    if ((was == static_cast<int>(MixViewPanel::Tab::Stack) || was == static_cast<int>(MixViewPanel::Tab::Focus)) &&
        state_.mixViewTab != was) {
        mixViewPanel.stack.cancelInteractions();
        if (!alive) return false;
        devices.cancelFunctionInteractions();
        if (!alive) return false;
        if (was == static_cast<int>(MixViewPanel::Tab::Focus))
            mixViewPanel.focusPage.setVisible(false);
        if (!alive) return false;
    }
    dirty_.mark(DirtySet::Layout);
    return true;
}
void AdiRootComponent::publishSelection(SelectionOrigin origin) {
    if (origin != SelectionOrigin::Other) devices.dismissSelectionStatus();
    const auto before = session_.selection().track;
    std::string why;
    if (!session_.select(arrangement.geometry.selection, why))
        fail(why);
    selectionGeneration_ = session_.generation();
    const auto track = session_.selection().track;
    if (track != before) {
        refreshSelectionArming();
        revealInLanes_ = origin == SelectionOrigin::Mixer ? track : 0;
        revealInMixer_ = origin == SelectionOrigin::Arrangement ? track : 0;
        if (origin != SelectionOrigin::Other)
            dirty_.mark(DirtySet::Layout);
    }
}
bool AdiRootComponent::changeSelectionArming(std::int64_t track) {
    if (!setSelectionArmedTrack || track == selectionArmedTrack_)
        return true;
    if (!setSelectionArmedTrack(track))
        return fail("The selected track's recording arm could not be updated.");
    selectionArmedTrack_ = track;
    setRecordStates(freshRecordStates());
    mark(DirtySet::Content);
    return true;
}
void AdiRootComponent::refreshSelectionArming() {
    const auto mode = commands_.selectionArm();
    const auto current = view_.current();
    const auto *track = current ? current->findTrack(session_.selection().track) : nullptr;
    const bool eligible = track && !track->frozen &&
                          ((mode == AppCommands::SelectionArm::All && armable(*track)) ||
                           (mode == AppCommands::SelectionArm::Midi && isMidiTrack(*track)));
    changeSelectionArming(eligible ? track->id : 0);
}
void AdiRootComponent::reconcileSelection(bool persist) noexcept {
    try {
        const auto current = view_.current();
        const auto *snapshot = current.get();
        if (snapshot == nullptr)
            return;
        if (arrangement.selectedMeter >= 0 && markerAt(snapshot->meters, arrangement.selectedMeter) == 0) {
            arrangement.selectedMeter = -1;
            arrangement.repaint();
        }
        if (arrangement.takeSelection) {
            const auto *takeTrack = snapshot->findTrack(arrangement.takeSelection->track);
            const bool laneExists = takeTrack != nullptr &&
                std::ranges::any_of(takeTrack->takeLanes, [&](const auto &lane) {
                    return lane.id == arrangement.takeSelection->lane;
                });
            if (!laneExists) {
                arrangement.takeSelection.reset();
                arrangement.repaint();
            }
        }
        // A restored advisory selection is presented by frame(), just like an edit
        // from another window. Don't overwrite it with this window's previous copy.
        if (selectionGeneration_ != session_.generation())
            return;
        auto &sel = arrangement.geometry.selection;
        // The normal generation change must not allocate. Check a single selection
        // directly, before constructing any temporary sets for a multi-selection.
        if (sel.picked.empty() && sel.pickedClips.empty() &&
            (sel.track == 0 || snapshot->findTrack(sel.track)) &&
            (sel.toTrack == 0 || snapshot->findTrack(sel.toTrack))) {
            if (sel.clip == 0)
                return;
            for (const auto &songTrack : snapshot->tracks)
                if (songTrack && std::ranges::any_of(songTrack->clips, [&](const auto &item) {
                        return item && item->id == sel.clip;
                    }))
                    return;
        }
        const auto before = sel;
        // Look for all missing IDs in one pass, including on large multi-clip selections.
        std::unordered_set<std::int64_t> missingTracks(sel.picked.begin(), sel.picked.end());
        if (sel.track != 0) missingTracks.insert(sel.track);
        if (sel.toTrack != 0) missingTracks.insert(sel.toTrack);
        std::unordered_set<std::int64_t> missingClips(sel.pickedClips.begin(), sel.pickedClips.end());
        if (sel.clip != 0) missingClips.insert(sel.clip);
        for (const auto &songTrack : snapshot->tracks) {
            if (missingTracks.empty() && missingClips.empty()) break;
            if (!songTrack) continue;
            missingTracks.erase(songTrack->id);
            if (!missingClips.empty())
                for (const auto &item : songTrack->clips) {
                    if (item) missingClips.erase(item->id);
                    if (missingClips.empty()) break;
                }
        }
        std::erase_if(sel.picked, [&](std::int64_t id) { return missingTracks.contains(id); });
        if (missingTracks.contains(sel.toTrack)) sel.toTrack = 0;
        if (missingTracks.contains(sel.track)) {
            sel.track = sel.toTrack = 0;
            sel.clearMaterial();
            for (const auto &candidate : snapshot->tracks)
                if (candidate && arrangement.geometry.shown(candidate->id)) {
                    sel.track = candidate->id;
                    break;
                }
        } else {
            std::erase_if(sel.pickedClips, [&](std::int64_t id) { return missingClips.contains(id); });
            if (missingClips.contains(sel.clip))
                sel.clip = sel.pickedClips.empty() ? std::int64_t{0} : sel.pickedClips.front();
        }
        if (!(sel == before)) {
            if (persist && !submitter_.store().exportInProgress()) {
                std::string ignored;
                (void)session_.select(sel, ignored);
            } else {
                session_.reconcile(sel);
            }
            selectionGeneration_ = session_.generation();
            if (sel.track != before.track)
                refreshSelectionArming();
            dirty_.mark(DirtySet::Layout);
        }
    } catch (...) {
    }
}
bool AdiRootComponent::submitEdit(const std::string &op, Payload payload, const char *label) {
    OpRequest request;
    request.opType = op;
    request.payload = std::move(payload);
    request.label = label;
    request.selBefore = session_.advisory();
    return edited(submitter_.submit(std::move(request)));
}
bool AdiRootComponent::submitEdits(std::vector<OpRequest> ops, const RackAutoSelect::Switches *copiedRacks) {
    if (ops.empty())
        return true;
    try {
        filter_scale::prepare(submitter_.store(), ops);
    } catch (const std::exception& e) {
        return fail(e.what());
    }
    ops.front().selBefore = session_.advisory();
    return edited(submitter_.submit(std::move(ops)), copiedRacks);
}
bool AdiRootComponent::checkSendPaths(const std::vector<std::int64_t> &ids) {
    try {
        const auto plan = trackRenderDocument_ ? engine::planGraph(trackRenderDocument_->session().model())
                                               : engine::planGraph(rows::readModel(editStore()));
        for (const auto id : ids)
            if (!sendPlanned(plan, id))
                return fail(missingSend);
        return true;
    } catch (const std::exception &e) {
        return fail(e.what());
    }
}
bool AdiRootComponent::submitRoutingEdits(std::vector<OpRequest> ops) {
    if (ops.empty())
        return true;
    try {
        filter_scale::prepare(submitter_.store(), ops);
    } catch (const std::exception &e) {
        return fail(e.what());
    }
    ops.front().selBefore = session_.advisory();
    return edited(submitRoutingBatch(submitter_, std::move(ops), validateAudioRouting));
}
bool AdiRootComponent::writeControllerPoint(const controllers::Address &address, const controllers::Point &point,
                                            const std::optional<std::int64_t> &expectedHead) {
    const std::array points{point};
    auto prepared = controllers::prepareWrite(editStore(), address.clipId, address.channel, address.controller,
                                              points);
    if (!prepared.ok)
        return fail(prepared.error);
    if ((address.id != 0 && prepared.address.id != address.id) || prepared.expectedHead != expectedHead)
        return fail("The MIDI controller envelope changed during the edit.");
    std::vector requests{std::move(prepared.request)};
    requests.front().selBefore = session_.advisory();
    return edited(submitter_.commitPrepared(requests, [&](Store &store, Actor) {
        prepared.request = std::move(requests.front());
        return controllers::commitPrepared(store, prepared);
    }));
}
bool AdiRootComponent::deleteControllerPoints(const controllers::Lane &lane, std::span<const std::uint64_t> points) {
    if (!lane.channel || !lane.controller || points.empty())
        return false;
    const controllers::Address address{lane.id, lane.clipId, static_cast<int>(*lane.channel),
                                       static_cast<int>(*lane.controller)};
    return submitEdits({controllers::deleteRequest(address, points)});
}
double AdiRootComponent::editRate() const noexcept {
    return sampleRate_ > 0 ? sampleRate_ : (reader_ ? reader_->sampleRate() : 48000.0);
}
bool AdiRootComponent::placeClips(const std::vector<ClipPlace> &places, const char *label) {
    const auto current = view_.current();
    if (!current || places.empty())
        return fail("Select a clip to move.");
    auto changes = landingKindChanges(places, label);
    if (!changes)
        return false;
    std::vector<edit_plan::Move> moves;
    moves.reserve(places.size());
    for (const auto &place : places)
        moves.push_back({place.clip, {place.track, std::nullopt}, {0, place.position}});
    edit_plan::Options options;
    options.referenceRate = editRate();
    options.policy = edit_plan::capturePolicy(commands_.settings());
    auto prepared = edit_plan::prepareMove(submitter_.store(), moves, options);
    if (!prepared.ok) {
        // Preserve the existing move for the planner's policy exclusions. A failed splice
        // must stop the whole edit before moving any material.
        if (options.policy.deleteOverlaps && !options.policy.mutedClipsAsDeleted &&
            prepared.error != "frozen placement requires TM-FC-04 policy" &&
            prepared.error != "frozen-group placement requires TM-FC-04 policy" &&
            prepared.error != "change or detach the take lane explicitly before moving it" &&
            prepared.error != edit_plan::toString(edit_plan::PlacementError::OverlappingIncoming))
            return commitEdit(std::move(prepared));
        std::vector<OpRequest> ops = std::move(*changes);
        for (const auto &place : places) {
            OpRequest op;
            op.opType = "clip.move";
            // Delete Overlaps is off or the planner declined the complete drag.
            // A single move cannot infer that batch policy from the destination.
            op.payload = {{"id", place.clip}, {"to", place.position}, {"track", place.track}, {"_keepOverlap", true}};
            op.label = label;
            ops.push_back(std::move(op));
        }
        const auto why = prepared.error;
        if (!submitEdits(std::move(ops)))
            return false;
        say("Moved, keeping what the clips land on: the engine does not place them here yet (" + why + ").");
        return true;
    }
    prepared.requests.insert(prepared.requests.begin(), changes->begin(), changes->end());
    if (!prepared.requests.empty())
        prepared.requests.front().label = label;
    return commitEdit(std::move(prepared));
}
std::vector<std::int64_t> AdiRootComponent::copyClips(const std::vector<ClipPlace> &places, const char *label) {
    const auto current = view_.current();
    if (!current || places.empty()) {
        fail("Select a clip to copy.");
        return {};
    }
    const auto changes = landingKindChanges(places, label);
    if (!changes)
        return {};
    std::vector<clip_edit::ClipPlacement> copies;
    std::vector<std::int64_t> ids;
    auto id = audio_drop_detail::newClipId(*current);
    for (const auto &place : places) {
        copies.push_back({place.clip, id, place.track, {0, place.position}});
        ids.push_back(id++);
    }
    auto prepared = clip_edit::prepareDuplicates(submitter_.store(), copies,
                                                 {editRate(), edit_plan::capturePolicy(commands_.settings())});
    if (prepared.ok)
        prepared.requests.insert(prepared.requests.begin(), changes->begin(), changes->end());
    if (prepared.ok && !prepared.requests.empty())
        prepared.requests.front().label = label;
    if (!commitEdit(std::move(prepared)))
        return {};
    return ids;
}
std::optional<std::vector<OpRequest>> AdiRootComponent::landingKindChanges(const std::vector<ClipPlace> &places,
                                                                           const char *label) {
    const auto current = view_.current();
    std::map<std::int64_t, std::pair<bool, bool>> landing; // what lands on each track: audio, MIDI
    for (const auto &place : places)
        for (const auto &t : current->tracks)
            if (t && (std::ranges::any_of(t->clips, [&](const auto &c) { return c && c->id == place.clip; }) ||
                      std::ranges::any_of(t->takeClips, [&](const auto &c) { return c && c->id == place.clip; })))
                (isMidiTrack(*t) ? landing[place.track].second : landing[place.track].first) = true;
    std::vector<OpRequest> changes;
    for (const auto &[track, family] : landing) {
        const auto *to = current->findTrack(track);
        if (to == nullptr || (to->kind != "audio" && !isMidiTrack(*to)) || !(isMidiTrack(*to) ? family.first : family.second))
            continue;
        auto change = family.first && family.second ? std::nullopt
                                                    : kindChangeFor(submitter_.store(), *current, track, family.second, label);
        if (!change) {
            fail("Audio clips go on an audio track and MIDI clips on a MIDI track, or on an empty one of either.");
            return std::nullopt;
        }
        changes.insert(changes.end(), change->begin(), change->end());
    }
    return changes;
}
bool AdiRootComponent::dropClipOnNewTrack(std::int64_t source, std::int64_t clip, std::int64_t position, bool copy) {
    const auto current = view_.current();
    const auto *track = current != nullptr ? current->findTrack(source) : nullptr;
    if (track == nullptr || (track->kind != "audio" && !isMidiTrack(*track)))
        return fail("A new clip track needs a source audio or MIDI track.");
    if (!copy && (track->frozen || track->frozenByGroup != 0))
        return fail("Unfreeze the source track before moving its clip.");
    std::string error;
    if (beforeClipTrackDrop && !beforeClipTrackDrop(error))
        return fail(std::move(error));

    using namespace track_edits_detail;
    try {
        const auto order = children(current->tracks, 0);
        const auto beforeFoot = std::find_if(order.begin(), order.end(), [](const auto *t) { return rank(*t) != 0; });
        const auto index = static_cast<std::int64_t>(beforeFoot - order.begin());
        auto drop = detail::copyTrackForClipDrop(submitter_.store().db(), source, clip, copy, track->parent, index,
                                                retainedDeviceId ? retainedDeviceId() : 0, &persistence_.rackAutoSelect());
        const char *label = copy ? "Copy Clip to New Track" : "Drop Clip(s)";
        std::vector<OpRequest> ops;
        ops.push_back(op("track.create", {{"id", drop.id}, {"kind", track->kind}, {"name", track->name},
                                           {"contents", std::move(drop.contents)}}, label));
        // Match Track Paste: moving out of a group gives the new track top-level routing and sends.
        if (track->parent != 0)
            ops.push_back(op("track.setParent", {{"id", drop.id}, {"parent", nullptr}}, label));
        for (std::size_t i = 0; i < order.size(); ++i) {
            const auto oldIndex = static_cast<std::int64_t>(i);
            const auto next = oldIndex + (oldIndex >= index ? 1 : 0);
            if (order[i]->indexInParent != next)
                ops.push_back(op("track.reorder", {{"id", order[i]->id}, {"index", next}}, label));
        }
        // The destination has no other material, so ordinary placement preserves the clip's time base.
        ops.push_back(op("clip.move", {{"id", drop.clip}, {"track", drop.id}, {"to", position}}, label));
        if (drop.moveEnvelopes) {
            drop.moveEnvelopes->label = label;
            ops.push_back(std::move(*drop.moveEnvelopes));
        }
        if (!submitEdits(std::move(ops), &drop.switches))
            return false;
        arrangement.revealTrack = drop.id;
        selectClip(drop.clip);
        return true;
    } catch (const std::exception &e) {
        return fail(e.what());
    }
}
bool AdiRootComponent::commitNoteDiff(notes::PreparedDiff prepared) {
    if (!prepared.ok) return fail(prepared.error);
    if (prepared.requests.empty()) return true;
    prepared.requests.front().selBefore = session_.advisory();
    return edited(submitter_.commitPrepared(std::move(prepared), notes::commitDiff));
}
bool AdiRootComponent::commitEdit(clip_edit::PreparedEdit prepared, std::optional<OpRequest> appended) {
    if (!prepared.ok)
        return fail(prepared.error.empty() ? "The edit could not be prepared." : prepared.error);
    if (prepared.requests.empty())
        return true;
    if (isRecording()) {
        if (const auto current = view_.current();
            current && (editMovesRecordingWindow(prepared.requests, current->transport) ||
                        (appended && editMovesRecordingWindow({*appended}, current->transport))))
            return fail(kRecordingLoopMessage);
    }
    prepared.requests.front().selBefore = session_.advisory();
    return edited(submitter_.commitPrepared(
        std::move(prepared),
        [](Store &store, clip_edit::PreparedEdit &p, Actor actor) { return clip_edit::commitPrepared(store, p, actor); },
        std::move(appended)));
}
namespace {
// The clip chosen by a click: the selection is that clip's own span (ArrangementView::select).
struct ChosenClip {
    const engine::TrackNode *track = nullptr;
    const engine::ClipNode *clip = nullptr;
};
ChosenClip chosenClip(const engine::Snapshot &current, const Selection &sel) {
    // A selection widened to other tracks (a drag across lanes, Shift or Ctrl/Cmd on a title) is a
    // time selection, whatever clip the press began on.
    if (sel.clip == 0 || (sel.toTrack != 0 && sel.toTrack != sel.track) || !sel.picked.empty())
        return {};
    const auto from = std::min(sel.start, sel.end), to = std::max(sel.start, sel.end);
    for (const auto &t : current.tracks)
        if (t)
            for (const auto &c : t->clips)
                if (c && c->id == sel.clip && from == c->posTicks && to == c->posTicks + c->lengthTicks)
                    return {t.get(), c.get()};
    return {};
}
struct ReverseTargets {
    std::vector<std::int64_t> clips;
    std::optional<std::pair<std::int64_t, std::int64_t>> range;
};
ReverseTargets reverseTargets(const engine::Snapshot &current, const ArrangementGeometry &geometry,
                              const SnapshotReader &reader) {
    ReverseTargets result;
    const auto &sel = geometry.selection;
    const auto [from, to] = std::minmax(sel.start, sel.end);
    if (from != to && !chosenClip(current, sel).clip && sel.pickedClips.empty())
        result.range.emplace(from, to);
    for (const auto &track : current.tracks) {
        if (!track || (result.range && !geometry.inSelection(reader, track->id)))
            continue;
        for (const auto &clip : track->clips) {
            if (!clip)
                continue;
            const bool chosen = result.range ? clip->posTicks < to && clip->posTicks + clip->lengthTicks > from
                                             : geometry.clipSelected(clip->id);
            if (!chosen)
                continue;
            if (!clip->audio || track->frozen || track->frozenByGroup != 0)
                return {};
            result.clips.push_back(clip->id);
        }
    }
    return result;
}
// R52 is still to be checked in Live. A focused track title provisionally pastes a device at the chain end.
constexpr bool kPasteDeviceFromTrackTitle = true;
bool holdsClips(const engine::TrackNode &t) { return t.kind == "audio" || isMidiTrack(t); }
std::string_view clipTrackKind(const engine::TrackNode &t) { return isMidiTrack(t) ? "midi" : std::string_view(t.kind); }
// A copied clip's kind, as its image holds it ("audio" or "midi").
std::string imageKind(const Payload &image) {
    if (image.contains("row") && image["row"].contains("kind") && image["row"]["kind"].is_string())
        return image["row"]["kind"].get<std::string>();
    return {};
}
std::string kindWord(std::string_view kind) { return kind == "midi" ? "a MIDI" : "an audio"; }
} // namespace
void AppCommands::ClipClipboard::rebase(const std::string &from, const std::string &to, Store &saved) {
    auto *file = std::visit([](auto &copy) { return fileOf(copy); }, held);
    if (!file || *file != from) return;
    *file = to;
    auto *clip = std::get_if<clip_edit::ClipCopy>(&held);
    if (!clip || !clip->image.contains("audioSource")) return;
    // First Save can retire the whole Untitled folder and rename an owned file
    // at a collision. Follow the same media, never a different row reusing its id.
    auto &source = clip->image.at("audioSource");
    SQLite::Statement row(saved.db(), "SELECT rel_path,abs_path_hint FROM media_files "
                                      "WHERE id=? AND coalesce(hash_blake3,'')=?");
    row.bind(1, clip->image.at("mediaKeys").front().at("id").get<std::int64_t>());
    row.bind(2, source.at("hash_blake3").get<std::string>());
    if (!row.executeStep()) return;
    source["folder"] = media::pathUtf8(media::projectFolder(saved));
    source["rel_path"] = row.isColumnNull(0) ? Payload(nullptr) : Payload(row.getColumn(0).getString());
    source["abs_path_hint"] = row.isColumnNull(1) ? Payload(nullptr) : Payload(row.getColumn(1).getString());
}
std::uint64_t AppCommands::clipboardWritten(ClipboardSource source) {
    latestClipboardSource_ = source;
    if (source != ClipboardSource::Arrangement)
        clipClipboard_.held = std::monostate{};
    ++clipboardGeneration_;
    manager.commandStatusChanged();
    return clipboardGeneration_;
}
bool AdiRootComponent::deviceClipboardFirst(DeviceChainStrip::Clip clip) const {
    // The device chain's when a device has the keyboard focus (Live's focus is where the command
    // goes); Paste also at the chain's chosen end while the Arrangement holds no copy.
    if (!devices.canClipboard(clip))
        return false;
    return devices.hasKeyboardFocus(true) ||
           (clip == DeviceChainStrip::Clip::Paste && commands_.clipClipboard().empty() &&
            !arrangement.canvas.hasAutomationSelection());
}
std::int64_t AdiRootComponent::titleDevicePasteTrack() const {
    if (!kPasteDeviceFromTrackTitle || !trackClipboardContext() || arrangement.canvas.hasAutomationSelection() ||
        !devices.paste || !devices.holdsCopy || !devices.holdsCopy())
        return 0;
    if (commands_.latestClipboardSource() != AppCommands::ClipboardSource::Device)
        return 0;
    const auto track = arrangement.geometry.selection.track;
    const auto current = view_.current();
    return track > 0 && current && current->findTrack(track) ? track : 0;
}
bool AdiRootComponent::canClipboard(int id) const {
    using Clip = DeviceChainStrip::Clip;
    const auto clip = id == AppCommands::Cut    ? Clip::Cut
                      : id == AppCommands::Copy ? Clip::Copy
                      : id == AppCommands::Paste ? Clip::Paste
                                                 : Clip::Duplicate;
    const auto command = id == AppCommands::Cut    ? ClipCommand::Cut
                         : id == AppCommands::Copy ? ClipCommand::Copy
                         : id == AppCommands::Paste ? ClipCommand::Paste
                                                    : ClipCommand::Duplicate;
    return devices.canClipboard(clip) || (clip == Clip::Paste && titleDevicePasteTrack() != 0) ||
           canClipClipboard(command);
}
namespace {
// The project file a clipboard copy names (`sourceFile`), as the engine reads the store's.
std::string projectFile(Store &store) {
    SQLite::Statement row(store.db(), "PRAGMA database_list");
    while (row.executeStep())
        if (row.getColumn(1).getString() == "main")
            return row.getColumn(2).getString();
    return {};
}
} // namespace
std::int64_t AdiRootComponent::pasteOrigin() const {
    // The top selected track that can hold clips, in the lanes' order, whichever way the selection
    // was made (an upward drag keeps the lower track as its anchor).
    for (const auto id : arrangement.geometry.selectedTracks(reader()))
        if (const auto *t = reader().findTrack(id); t != nullptr && arrangement.geometry.shown(id) && holdsClips(*t))
            return id;
    return 0;
}
clip_edit::MidiConsolidation AdiRootComponent::prepareMidiConsolidation() const {
    clip_edit::MidiConsolidation unavailable;
    unavailable.edit.error = "Select at least two whole MIDI clips on the same Arrangement track.";
    const auto current = view_.current();
    const auto &geo = arrangement.geometry;
    const auto &sel = geo.selection;
    if (!current || !arrangement.isVisible() || arrangement.canvas.hasAutomationSelection() ||
        noteEditorHasContext() || sel.track == 0)
        return unavailable;
    if (submitter_.store().readOnly()) {
        unavailable.edit.error = "This project is read-only.";
        return unavailable;
    }
    auto tracks = geo.selectedTracks(reader());
    if (tracks.size() != 1 || !geo.shown(tracks.front()))
        return unavailable;
    const auto *track = current->findTrack(tracks.front());
    if (track == nullptr || (track->kind != "midi" && track->kind != "instrument"))
        return unavailable;
    auto begin = std::min(sel.start, sel.end), end = std::max(sel.start, sel.end);
    std::vector<std::int64_t> picked;
    if (sel.clip != 0) {
        picked = geo.selectedClips();
        if (picked.size() < 2)
            return unavailable;
        begin = std::numeric_limits<std::int64_t>::max();
        end = 0;
        std::size_t found = 0;
        for (const auto &clip : track->clips)
            if (geo.clipSelected(clip->id)) {
                begin = std::min(begin, clip->posTicks);
                end = std::max(end, clip->posTicks + clip->lengthTicks);
                ++found;
            }
        if (found != picked.size())
            return unavailable;
    }
    if (begin >= end)
        return unavailable;
    const edit_plan::Options options{editRate(), edit_plan::capturePolicy(commands_.settings())};
    return clip_edit::prepareMidiConsolidation(submitter_.store(), {std::move(tracks), {0, begin}, {0, end}}, picked, options);
}
std::optional<clip_edit::RangeSelection> AdiRootComponent::renderSelection(bool bounce) const {
    const auto current = view_.current();
    const auto &geo = arrangement.geometry;
    const auto &sel = geo.selection;
    if (!current || !arrangement.isVisible() || arrangement.canvas.hasAutomationSelection() ||
        noteEditorHasContext() || sel.track == 0 || submitter_.store().readOnly() ||
        (bounce && !trackRenderDocument_) || (trackRenderDocument_ && trackRenderDocument_->trackRenderRunning()))
        return {};
    const bool picked = sel.clip != 0;
    auto begin = picked ? std::numeric_limits<std::int64_t>::max() : std::min(sel.start, sel.end);
    auto end = picked ? std::int64_t{} : std::max(sel.start, sel.end);
    const auto selected = geo.selectedTracks(reader());
    if (bounce && !picked && begin < end && selected.size() == 1 && arrangement.tree().isGroup(sel.track)) {
        const auto *group = current->findTrack(sel.track);
        if (!group || !geo.shown(sel.track) || !canRenderTrack(TrackRenderAction::BounceToNewTrack, *group))
            return {};
        const auto members = arrangement.tree().shows(sel.track);
        for (const auto &member : current->tracks)
            if (member->kind != "master" && members.contains(member->id))
                for (const auto &clip : member->clips)
                    if (!clip->laneId && !clip->muted && clip->posTicks < end && clip->posTicks + clip->lengthTicks > begin)
                        return clip_edit::RangeSelection{{sel.track}, {0, begin}, {0, end}};
        return {};
    }
    std::vector<std::int64_t> tracks;
    std::size_t count = 0;
    for (const auto &track : current->tracks) {
        if (!picked && std::find(selected.begin(), selected.end(), track->id) == selected.end())
            continue;
        bool included = false;
        for (const auto &clip : track->clips) {
            const auto last = clip->posTicks + clip->lengthTicks;
            if (clip->laneId || (picked ? !geo.clipSelected(clip->id) : clip->posTicks >= end || last <= begin))
                continue;
            if (!geo.shown(track->id) || (bounce ? !canRenderTrack(TrackRenderAction::BounceToNewTrack, *track)
                                                 : track->frozen || track->frozenByGroup || track->kind != "audio"))
                return {};
            if (picked) {
                begin = std::min(begin, clip->posTicks);
                end = std::max(end, last);
                ++count;
            }
            included |= !clip->muted;
        }
        if (included)
            tracks.push_back(track->id);
    }
    if (tracks.empty() || begin >= end || (picked && count != geo.selectedClips().size()))
        return {};
    return clip_edit::RangeSelection{std::move(tracks), {0, begin}, {0, end}};
}
bool AdiRootComponent::canConsolidateMidi() const {
    return prepareMidiConsolidation().edit.ok;
}
bool AdiRootComponent::canClipClipboard(ClipCommand command) const {
    const auto current = view_.current();
    if (!current)
        return false;
    const auto &sel = arrangement.geometry.selection;
    const auto &board = commands_.clipClipboard();
    const bool envelopeCopy = std::holds_alternative<AppCommands::ClipClipboard::EnvelopeCopy>(board.held);
    if (arrangement.canvas.hasAutomationSelection())
        return command == ClipCommand::Paste ? envelopeCopy : sel.start != sel.end;
    if (command == ClipCommand::Paste) {
        if (std::holds_alternative<AppCommands::TrackCopy>(board.held))
            return trackClipboardContext();
        return !board.empty() && !envelopeCopy && pasteOrigin() != 0;
    }
    if (trackClipboardContext())
        if (const auto *track = current->findTrack(sel.track); track != nullptr && track->kind != "master")
            return true;
    if (!sel.pickedClips.empty() || chosenClip(*current, sel).clip != nullptr)
        return true;
    if (sel.start == sel.end)
        return false;
    for (const auto id : arrangement.geometry.selectedTracks(reader()))
        if (const auto *t = reader().findTrack(id); t != nullptr && arrangement.geometry.shown(id) && holdsClips(*t))
            return true;
    return false;
}
bool AdiRootComponent::trackClipboardContext() const {
    const auto &sel = arrangement.geometry.selection;
    if (sel.clip != 0 || !sel.pickedClips.empty() || sel.start != sel.end)
        return false;
    const auto *focus = juce::Component::getCurrentlyFocusedComponent();
    return focus == &arrangement.headers ||
           (dynamic_cast<const MixerStrip *>(focus) != nullptr && mixerView.isParentOf(focus));
}
bool AdiRootComponent::trackGroupingContext() const {
    return !noteEditorHasContext() && !devices.hasKeyboardFocus(true) && !mixViewPanel.stack.hasKeyboardFocus(true) &&
           !mixViewPanel.hasAnalyzerControlFocus() && !mixViewPanel.hasChannelControlFocus() &&
           !mixViewPanel.hasFocusPageControlFocus() &&
           dynamic_cast<const juce::TextEditor *>(juce::Component::getCurrentlyFocusedComponent()) == nullptr;
}
bool AdiRootComponent::trackClipboard(ClipCommand command) {
    using track_edits_detail::children;
    using track_edits_detail::op;
    using track_edits_detail::rank;
    if (command != ClipCommand::Paste)
        settleRemoteMidi(); // a mapped knob still turning lands first: the copy has it, and Undo of a Cut too
    auto &board = commands_.clipClipboard();
    auto &store = submitter_.store();
    auto &sel = arrangement.geometry.selection;
    const auto current = view_.current();
    if (!current || !trackClipboardContext())
        return fail("Select a track by its title to use the track clipboard.");
    // SC-688: Cut, Copy and Duplicate take every selected track, as Delete does. A group
    // selected with its children covers them.
    std::vector<const engine::TrackNode *> sources;
    try {
        AppCommands::TrackCopy copy;
        if (command == ClipCommand::Paste) {
            const auto *held = std::get_if<AppCommands::TrackCopy>(&board.held);
            if (held == nullptr || held->sourceFile != projectFile(store) || held->tracks.empty())
                return fail("Copy the track in this project before pasting it.");
            copy = *held;
        } else {
            // A second command can arrive before the next frame presents the new order.
            const SnapshotReader fresh(current);
            auto selected = arrangement.geometry.selectedTracks(fresh);
            if (!arrangement.geometry.order.fits(fresh)) {
                std::vector<TrackRow> trackRows;
                rowsFromSnapshot(fresh, trackRows);
                TrackOrder freshOrder;
                freshOrder.build(fresh, trackRows);
                const auto &places = freshOrder.places();
                std::ranges::stable_sort(selected, {}, [&](std::int64_t id) {
                    return std::ranges::find_if(places, [&](const TrackPlace &place) { return place.id == id; }) -
                           places.begin();
                });
            }
            for (const auto id : selected) {
                const auto *track = current->findTrack(id);
                if (track == nullptr || track->kind == "master")
                    return fail("Select a track other than Main.");
                bool covered = false;
                auto parentId = track->parent;
                for (std::size_t depth = 0; parentId != 0 && depth < current->tracks.size(); ++depth) {
                    if (std::find(selected.begin(), selected.end(), parentId) != selected.end()) {
                        covered = true;
                        break;
                    }
                    const auto *parent = current->findTrack(parentId);
                    parentId = parent != nullptr ? parent->parent : 0;
                }
                if (!covered)
                    sources.push_back(track);
            }
            if (sources.empty())
                return fail("Select a track other than Main.");
            std::string error;
            if (command == ClipCommand::Cut && beforeDeleteTrack && !beforeDeleteTrack(selected, error))
                return fail(std::move(error));
            copy.sourceFile = projectFile(store);
            for (const auto *source : sources) {
                AppCommands::TrackCopy::Track track{source->kind, source->name, source->parent, source->indexInParent,
                                                    detail::captureTrackForCopy(store.db(), source->id)};
                track.switches = detail::captureTrackSwitches(track.contents, persistence_.rackAutoSelect());
                if (command != ClipCommand::Cut && copyTrackDevices) {
                    OpTransactionInputs inputs;
                    if (!copyTrackDevices(track.contents, inputs, error))
                        return fail(std::move(error));
                    for (auto &blob : inputs.stateBlobs)
                        if (std::none_of(copy.inputs.stateBlobs.begin(), copy.inputs.stateBlobs.end(),
                                         [&](const auto &kept) { return kept.hash == blob.hash; }))
                            copy.inputs.stateBlobs.push_back(std::move(blob));
                }
                for (const auto &row : track.contents.at("rows"))
                    if (row.at("table") == "tracks" && row.at("before").at("kind") == "master")
                        return fail("The Main track cannot be copied.");
                copy.tracks.push_back(std::move(track));
            }
            if (command == ClipCommand::Cut || command == ClipCommand::Copy) {
                if (command == ClipCommand::Cut) {
                    std::vector<OpRequest> deletes;
                    for (const auto *source : sources)
                        deletes.push_back(op("track.delete", {{"id", source->id}}, "Cut Track"));
                    if (!submitEdits(std::move(deletes)))
                        return false;
                    sel.track = sel.toTrack = 0;
                    sel.picked.clear();
                    publishSelection();
                }
                commands_.setArrangementClipboard(std::move(copy));
                error_.clear();
                dirty_.mark(DirtySet::Status);
                commands_.manager.commandStatusChanged();
                return true;
            }
        }

        // A duplicate goes immediately under its source; duplicates of several tracks go together
        // under the last of them that shares their parent. A paste goes under the selected track.
        // Without a paste destination, each copy goes back to its track's original position if possible.
        const auto *chosen = command == ClipCommand::Paste ? current->findTrack(sel.track) : nullptr;
        if (chosen != nullptr && chosen->kind == "master")
            chosen = nullptr;
        struct Slot {
            const engine::TrackNode *track = nullptr; // nullptr: the copy numbered `copy`
            std::size_t copy = 0;
            int rank = 0;
        };
        std::map<std::int64_t, std::vector<Slot>> orders; // each parent's children as they will be
        const auto orderOf = [&](std::int64_t parent) -> std::vector<Slot> & {
            const auto [found, fresh] = orders.try_emplace(parent);
            if (fresh)
                for (const auto *sibling : children(current->tracks, parent))
                    found->second.push_back({sibling, 0, rank(*sibling)});
            return found->second;
        };
        std::vector<std::int64_t> parents(copy.tracks.size()), sourceParents(copy.tracks.size());
        std::map<std::pair<std::int64_t, int>, std::size_t> lastCopy; // the copy placed last, per parent and rank
        for (std::size_t k = 0; k < copy.tracks.size(); ++k) {
            const auto &held = copy.tracks[k];
            const auto *anchor = command == ClipCommand::Duplicate ? sources[k] : chosen;
            const auto sourceParent = current->findTrack(held.parent) ? held.parent : 0;
            const auto parent = anchor != nullptr ? anchor->parent : sourceParent;
            const int newRank = held.kind == "return" ? 1 : 0;
            auto &order = orderOf(parent);
            const auto first = std::find_if(order.begin(), order.end(), [&](const Slot &slot) { return slot.rank >= newRank; });
            const auto end = std::find_if(first, order.end(), [&](const Slot &slot) { return slot.rank > newRank; });
            auto place = end;
            if (anchor == nullptr) {
                const auto room = end - first;
                place = first + std::clamp<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(held.index) - (first - order.begin()),
                                                           0, room);
            } else if (const auto last = lastCopy.find({parent, newRank}); last != lastCopy.end()) {
                place = std::next(std::find_if(first, end, [&](const Slot &slot) {
                    return slot.track == nullptr && slot.copy == last->second;
                }));
            } else {
                for (auto at = first; at != end; ++at) {
                    const bool isAnchor = command == ClipCommand::Duplicate
                                              ? std::find(sources.begin(), sources.end(), at->track) != sources.end()
                                              : at->track == chosen;
                    if (isAnchor)
                        place = std::next(at);
                }
            }
            order.insert(place, Slot{nullptr, k, newRank});
            lastCopy[{parent, newRank}] = k;
            parents[k] = parent;
            sourceParents[k] = sourceParent;
        }
        const auto label = command == ClipCommand::Duplicate ? "Duplicate Track" : "Paste Track";
        const auto retained = retainedDeviceId ? retainedDeviceId() : 0;
        RowIds ids(store.db());
        std::vector<std::int64_t> made;
        std::vector<OpRequest> requests;
        RackAutoSelect::Switches copiedRacks;
        for (std::size_t k = 0; k < copy.tracks.size(); ++k) {
            auto &held = copy.tracks[k];
            const auto &order = orders.at(parents[k]);
            const auto at = std::find_if(order.begin(), order.end(), [&](const Slot &slot) {
                return slot.track == nullptr && slot.copy == k;
            });
            const auto index = static_cast<std::int64_t>(at - order.begin());
            auto contents = detail::copyTrackContents(store.db(), held.contents, sourceParents[k], index, retained,
                                                      &ids, &held.switches);
            copiedRacks.merge(held.switches);
            const auto id = contents.at("root").get<std::int64_t>();
            made.push_back(id);
            requests.push_back(op("track.create", {{"id", id}, {"kind", held.kind}, {"name", held.name},
                                                   {"contents", std::move(contents)}}, label));
            // Moving a pasted track between groups follows the standard automatic
            // Main route and grouped-send rules.
            if (parents[k] != sourceParents[k])
                requests.push_back(op("track.setParent", {{"id", id}, {"parent", track_edits_detail::parentValue(parents[k])}},
                                      label));
        }
        for (const auto &[parent, order] : orders)
            for (std::size_t i = 0; i < order.size(); ++i)
                if (order[i].track != nullptr && order[i].track->indexInParent != static_cast<std::int64_t>(i))
                    requests.push_back(op("track.reorder", {{"id", order[i].track->id}, {"index", static_cast<std::int64_t>(i)}},
                                          label));
        if (copy.inputs.stateBlobs.empty()) {
            if (!submitEdits(std::move(requests), &copiedRacks)) return false;
        } else {
            CommitOptions options;
            options.expectHead.emplace(OpJournal(store).headSeq());
            requests.front().selBefore = session_.advisory();
            if (!edited(submitter_.commitPrepared(requests, [&](Store &destination, Actor) {
                    return OpJournal(destination).commitCaptured(requests, appliedSource(destination), options, copy.inputs);
                }), &copiedRacks))
                return false;
        }
        sel.track = made.front();
        sel.toTrack = 0;
        sel.picked.assign(std::next(made.begin()), made.end());
        arrangement.revealTrack = made.front();
        arrangement.changed();
        return true;
    } catch (const std::exception &e) {
        return fail(e.what());
    }
}
namespace {
// Song Tempo lives in tempo_map. Capture ticks relative to the selection, including
// its played start value even where the selection cuts through a ramp.
std::vector<automation::NativeSpliceKnot> tempoSpan(const engine::Snapshot &snapshot,
                                                   std::int64_t begin, std::int64_t end) {
    std::vector<automation::NativeSpliceKnot> result(1);
    result.front().point.value = snapshot.tempo->bpmAt(begin);
    for (const auto &point : snapshot.songTempo->envelopes.front()->points) {
        if (point.time >= end)
            break;
        if (point.time <= begin) {
            result.front().point.curve = point.curve;
            result.front().point.tension = point.tension;
        } else
            result.push_back({{point.time - begin, point.value, point.tension, point.curve, 0, 0, 0}, {}});
    }
    if (end > begin)
        result.push_back({{end - begin, snapshot.tempo->bpmAt(end), 0.f, 0, 0, 0, 0}, {}});
    return result;
}
} // namespace

bool AdiRootComponent::deleteTempoSpan(std::int64_t begin, std::int64_t end, const char *label) {
    const auto snapshot = current();
    if (!snapshot || !snapshot->songTempo)
        return false;
    std::vector<std::uint64_t> remove;
    std::vector<engine::AutomationPointNode> join;
    for (const auto &point : snapshot->songTempo->envelopes.front()->points) {
        if (point.time >= end)
            break;
        if (point.time < begin) {
            if (point.id)
                join.assign(1, {point.id, point.time, point.value});
        } else if (point.id)
            remove.push_back(point.id);
    }
    return remove.empty() || editSongTempo(std::move(join), std::move(remove), label);
}

bool AdiRootComponent::deleteAutomationRange() {
    const auto lanes = arrangement.canvas.automationRangeLanes();
    if (!lanes)
        return fail("Select the automation lanes again. A selected control is unavailable.");
    const auto &sel = arrangement.geometry.selection;
    const auto from = std::min(sel.start, sel.end), to = std::max(sel.start, sel.end);
    if (from == to)
        return fail("Select a time range in the automation lane first.");
    if (const auto snapshot = current(); snapshot && snapshot->songTempo && lanes->size() == 1 &&
        lanes->front().id == snapshot->songTempo->id)
        return deleteTempoSpan(from, to, "Delete Automation Range");
    auto prepared = edit::prepareDeleteAutomationRange(submitter_.store(), *lanes, from, to, editRate());
    if (!prepared.requests.empty())
        prepared.requests.front().label = "Delete Automation Range";
    return commitEdit(std::move(prepared));
}
bool AdiRootComponent::automationClipboard(ClipCommand command) {
    using EnvelopeCopy = AppCommands::ClipClipboard::EnvelopeCopy;
    const auto lanes = arrangement.canvas.automationRangeLanes();
    if (!lanes)
        return fail("Select the automation lanes again. A selected control is unavailable.");
    const auto &sel = arrangement.geometry.selection;
    const auto from = std::min(sel.start, sel.end), to = std::max(sel.start, sel.end);
    auto &store = submitter_.store();
    auto &board = commands_.clipClipboard();
    const auto rate = editRate();
    const auto snapshot = current();
    const bool tempoLane = snapshot && snapshot->songTempo && snapshot->tempo && lanes->size() == 1 &&
                           lanes->front().id == snapshot->songTempo->id;
    const auto paste = [&](const EnvelopeCopy &held, std::int64_t at, const char *label) {
        const auto &copy = held.range;
        if (at < 0 || copy.ticks <= 0 || copy.ticks > std::numeric_limits<std::int64_t>::max() - at)
            return fail("The automation paste is outside the supported timeline.");
        if (tempoLane != !held.tempo.empty())
            return fail("Paste Song Tempo into its own lane.");
        if (tempoLane) {
            auto knots = held.tempo;
            for (auto &knot : knots)
                knot.point.time += at;
            if (!replaceAutomationRange(lanes->front().id, at, at + copy.ticks, knots, label))
                return false;
            arrangement.canvas.selectAutomationSpan(at, at + copy.ticks);
            return true;
        }
        auto prepared = edit::preparePasteAutomationRange(store, copy, *lanes, at, rate);
        if (!prepared.requests.empty())
            prepared.requests.front().label = label;
        if (!commitEdit(std::move(prepared)))
            return false;
        arrangement.canvas.selectAutomationSpan(at, at + copy.ticks);
        return true;
    };
    if (command == ClipCommand::Paste) {
        const auto *copy = std::get_if<EnvelopeCopy>(&board.held);
        if (!copy)
            return fail("Copy a time range in an automation lane first.");
        if (copy->sourceFile != projectFile(store))
            return fail("The clipboard holds automation from another project. Copy it again in this one.");
        return paste(*copy, from != to ? from : sel.insert, "Paste Automation Range");
    }
    if (from == to)
        return fail("Select a time range in the automation lane first.");
    EnvelopeCopy copy;
    copy.sourceFile = projectFile(store);
    if (tempoLane) {
        copy.range.ticks = to - from;
        copy.range.ok = true;
        copy.tempo = tempoSpan(*snapshot, from, to);
    } else {
        copy.range = edit::copyAutomationRange(store, *lanes, from, to, rate);
        if (!copy.range.ok)
            return fail(copy.range.error);
    }
    if (command == ClipCommand::Duplicate)
        return paste(copy, to, "Duplicate Automation Range");
    if (command == ClipCommand::Cut && tempoLane) {
        if (!deleteTempoSpan(from, to, "Cut Automation Range"))
            return false;
    } else if (command == ClipCommand::Cut) {
        auto prepared = edit::prepareDeleteAutomationRange(store, *lanes, from, to, rate);
        if (!prepared.requests.empty())
            prepared.requests.front().label = "Cut Automation Range";
        if (!commitEdit(std::move(prepared)))
            return false;
    }
    commands_.setArrangementClipboard(std::move(copy));
    error_.clear();
    dirty_.mark(DirtySet::Status);
    commands_.manager.commandStatusChanged();
    return true;
}
bool AdiRootComponent::clipClipboard(ClipCommand command) {
    if (arrangement.canvas.hasAutomationSelection())
        return automationClipboard(command);
    const auto current = view_.current();
    if (!current)
        return fail("The clipboard needs an open project.");
    auto &sel = arrangement.geometry.selection;
    auto &board = commands_.clipClipboard();
    if (command == ClipCommand::Paste && std::holds_alternative<AppCommands::TrackCopy>(board.held))
        return trackClipboard(command);
    if (command != ClipCommand::Paste && sel.track != 0 && trackClipboardContext())
        return trackClipboard(command);
    auto &store = submitter_.store();
    const auto rate = editRate();
    const edit_plan::Options options{rate, edit_plan::capturePolicy(commandSettings())};
    const auto from = std::min(sel.start, sel.end), to = std::max(sel.start, sel.end);
    const auto chosen = chosenClip(*current, sel);
    const bool range = chosen.clip == nullptr && from != to;
    clip_edit::RangeSelection selection{arrangement.geometry.selectedTracks(reader()), {0, from}, {0, to}};
    // The time selection's tracks the lanes show that can hold clips, in the lanes' order: the
    // same rule Paste puts a range back by, so a range returns onto the tracks it came from.
    selection.tracks.erase(std::remove_if(selection.tracks.begin(), selection.tracks.end(),
                                          [&](std::int64_t id) {
                                              const auto *t = reader().findTrack(id);
                                              return t == nullptr || !arrangement.geometry.shown(id) || !holdsClips(*t);
                                          }),
                           selection.tracks.end());
    if (command != ClipCommand::Paste && sel.pickedClips.empty() && chosen.clip == nullptr &&
        (!range || selection.tracks.empty()))
        return fail("Select a device, a clip, or a time selection on tracks with clips, first.");
    // A clip chosen after an edit: the new one, at its span in the refreshed snapshot.
    const auto chooseClip = [&](std::int64_t id) {
        if (const auto after = view_.current())
            for (const auto &t : after->tracks)
                if (t)
                    for (const auto &c : t->clips)
                        if (c && c->id == id) {
                            sel.track = t->id;
                            sel.toTrack = 0;
                            sel.clip = id;
                            sel.pickedClips.clear();
                            sel.insert = sel.start = c->posTicks;
                            sel.end = c->posTicks + c->lengthTicks;
                            sel.marked = true;
                        }
    };
    const auto chooseClips = [&](const std::vector<std::int64_t> &ids) {
        chooseClip(ids.front());
        sel.picked.clear();
        sel.pickedClips.assign(std::next(ids.begin()), ids.end());
    };
    const auto timeSelection = [&](std::int64_t first, std::int64_t last, std::int64_t a, std::int64_t b) {
        sel.track = first;
        sel.toTrack = last == first ? 0 : last;
        sel.clip = 0;
        sel.pickedClips.clear();
        sel.insert = sel.start = a;
        sel.end = b;
        sel.marked = true;
    };
    // A command that worked clears an earlier refusal: an empty edit commits nothing, so nothing
    // else would.
    const auto succeeded = [&] {
        error_.clear();
        dirty_.mark(DirtySet::Status);
        arrangement.changed();
    };
    if (command != ClipCommand::Paste && !sel.pickedClips.empty()) {
        const auto ids = arrangement.geometry.selectedClips();
        std::vector<std::int64_t> lanes;
        std::vector<ClipPlace> places;
        std::size_t firstLane = 0, lastLane = 0;
        auto begin = std::numeric_limits<std::int64_t>::max();
        std::int64_t end = 0;
        for (const auto &row : arrangement.geometry.rows(reader())) {
            const auto *track = row.track;
            if (!arrangement.geometry.shown(track->id) || !holdsClips(*track))
                continue;
            const auto lane = lanes.size();
            lanes.push_back(track->id);
            for (const auto &clip : track->clips) {
                if (!clip || !arrangement.geometry.clipSelected(clip->id))
                    continue;
                if (places.empty())
                    firstLane = lane;
                lastLane = lane;
                begin = std::min(begin, clip->posTicks);
                end = std::max(end, clip->posTicks + clip->lengthTicks);
                places.push_back({clip->id, track->id, clip->posTicks});
            }
        }
        if (places.size() != ids.size() || end <= begin)
            return fail("The selected clips are no longer in the Arrangement.");

        if (command == ClipCommand::Duplicate) {
            const auto span = end - begin;
            if (end > std::numeric_limits<std::int64_t>::max() - span)
                return fail("The duplicates would extend past the end of the timeline.");
            for (auto &place : places)
                place.position += span;
            const auto copies = copyClips(places, "Duplicate Clips");
            if (copies.empty())
                return false;
            chooseClips(copies);
        } else {
            clip_edit::RangeSelection group{{}, {0, begin}, {0, end}};
            for (auto lane = firstLane; lane <= lastLane; ++lane)
                group.tracks.push_back(lanes[lane]);
            if (command == ClipCommand::Cut) {
                auto cut = clip_edit::prepareCutClips(store, group, ids, options);
                if (!cut.copy.ok)
                    return fail(cut.copy.error);
                if (!commitEdit(std::move(cut.edit)))
                    return false;
                commands_.setArrangementClipboard(std::move(cut.copy));
                timeSelection(group.tracks.front(), group.tracks.front(), begin, begin);
            } else {
                auto copy = clip_edit::copySelectedClips(store, group, ids, options);
                if (!copy.ok)
                    return fail(copy.error);
                commands_.setArrangementClipboard(std::move(copy));
            }
            commands_.manager.commandStatusChanged();
        }
        succeeded();
        return true;
    }
    switch (command) {
    case ClipCommand::Copy: {
        if (chosen.clip != nullptr) {
            auto copy = clip_edit::copyClip(store, chosen.clip->id, options);
            if (!copy.ok)
                return fail(copy.error);
            commands_.setArrangementClipboard(std::move(copy));
        } else {
            auto copy = clip_edit::copyRange(store, selection, options);
            if (!copy.ok)
                return fail(copy.error);
            commands_.setArrangementClipboard(std::move(copy));
        }
        // Copy writes nothing, so nothing else clears an earlier refusal from the Status Bar.
        error_.clear();
        dirty_.mark(DirtySet::Status);
        commands_.manager.commandStatusChanged();
        return true;
    }
    case ClipCommand::Cut: {
        // The copy is kept only once the cut is in, so a refused Cut leaves the clipboard as it was.
        if (chosen.clip != nullptr) {
            auto cut = clip_edit::prepareCutClip(store, chosen.clip->id, options);
            if (!cut.copy.ok)
                return fail(cut.copy.error);
            if (!commitEdit(std::move(cut.edit)))
                return false;
            commands_.setArrangementClipboard(std::move(cut.copy));
            timeSelection(chosen.track->id, chosen.track->id, from, from);
        } else {
            auto cut = clip_edit::prepareCutRange(store, selection, options);
            if (!cut.copy.ok)
                return fail(cut.copy.error);
            if (!commitEdit(std::move(cut.edit)))
                return false;
            commands_.setArrangementClipboard(std::move(cut.copy));
        }
        commands_.manager.commandStatusChanged();
        succeeded();
        return true;
    }
    case ClipCommand::Paste: {
        if (std::holds_alternative<AppCommands::ClipClipboard::EnvelopeCopy>(board.held))
            return fail("Select an automation lane to paste its envelope.");
        if (board.empty())
            return fail("Copy a clip or a time selection first.");
        // At the insert marker, or a time selection's start.
        const auto at = from != to ? from : sel.marked ? sel.insert : 0;
        // Range and time copies still refer to their project's tracks.
        const auto heldFile = board.sourceFile();
        if (!heldFile.empty() && heldFile != projectFile(store) && !std::holds_alternative<clip_edit::ClipCopy>(board.held))
            return fail("The clipboard holds a copy from another project: copy again in this one.");
        const auto origin = pasteOrigin();
        const auto *track = reader().findTrack(origin);
        if (track == nullptr || !holdsClips(*track))
            return fail("Select an audio or MIDI track to paste on.");
        if (const auto *copy = std::get_if<clip_edit::ClipCopy>(&board.held)) {
            // Audio on audio tracks, MIDI on MIDI tracks, as Live places them.
            if (const auto kind = imageKind(copy->image); !kind.empty() && kind != clipTrackKind(*track))
                return fail("The copied clip goes on " + kindWord(kind) + " track: " + shownName(arrangement.geometry, reader(), track->id) + " is " +
                            kindWord(clipTrackKind(*track)) + " track.");
            // A new identity, never the copied clip's own: after a Cut of the newest clip, the
            // project's next free id is the one the copy still carries.
            auto id = audio_drop_detail::newClipId(*current);
            if (copy->image.contains("id") && copy->image["id"].is_number_integer())
                id = std::max(id, copy->image["id"].get<std::int64_t>() + 1);
            auto paste = clip_edit::preparePaste(store, *copy, id, track->id, {0, at}, options);
            auto notice = std::move(paste.notice);
            if (!commitEdit(std::move(paste)))
                return false;
            chooseClip(id);
            succeeded();
            if (!notice.empty())
                say(std::move(notice));
            return true;
        } else {
            // A Time copy's material goes back onto the tracks it came from, at the paste point,
            // without inserting time (Paste Time inserts it). Its track list is the whole Set's,
            // Main and the returns too, so it is not laid out from the selected track.
            if (const auto *time = std::get_if<clip_edit::TimeCopy>(&board.held)) {
                if (!commitEdit(clip_edit::preparePasteRange(store, time->material, time->material.selection.tracks,
                                                             {0, at}, options)))
                    return false;
                timeSelection(origin, origin, at, at + time->ticks);
                succeeded();
                return true;
            }
            const auto &rangeCopy = std::get<clip_edit::RangeCopy>(board.held);
            // As many tracks as the copy came from, in order, from the selected one: the shown
            // tracks that can hold clips.
            const auto wanted = rangeCopy.selection.tracks.size();
            std::vector<std::int64_t> targets;
            bool reached = false;
            for (const auto row : arrangement.geometry.rows(reader())) {
                reached = reached || row.track->id == origin;
                if (reached && targets.size() < wanted && arrangement.geometry.shown(row.track->id) &&
                    holdsClips(*row.track))
                    targets.push_back(row.track->id);
            }
            if (targets.size() < wanted)
                return fail("The copy reaches " + std::to_string(wanted) + " tracks: select a track with " +
                            std::to_string(wanted - 1) + (wanted == 2 ? " more" : " more tracks") +
                            " below it that can hold clips.");
            // Each source track's material onto a track of its kind: the source's kind from the
            // project, else from its copied clips.
            for (std::size_t i = 0; i < wanted; ++i) {
                if (!rangeCopy.clearsRange &&
                    std::none_of(rangeCopy.images.begin(), rangeCopy.images.end(), [i, wanted](const auto &image) {
                        return image.value("trackIndex", wanted) == i;
                    }))
                    continue;
                const auto source = rangeCopy.selection.tracks[i];
                std::string kind;
                if (const auto *t = reader().findTrack(source))
                    kind = clipTrackKind(*t);
                for (const auto &image : rangeCopy.images)
                    if (kind.empty() && image.contains("row") && image["row"].value("track_id", std::int64_t{0}) == source)
                        kind = imageKind(image);
                const auto *target = reader().findTrack(targets[i]);
                if (!kind.empty() && target != nullptr && clipTrackKind(*target) != kind)
                    return fail("The copy's track " + std::to_string(i + 1) + " goes on " + kindWord(kind) +
                                " track: " + shownName(arrangement.geometry, reader(), target->id) + " is " +
                                kindWord(clipTrackKind(*target)) + " track.");
            }
            auto paste = clip_edit::preparePasteRange(store, rangeCopy, targets, {0, at}, options);
            std::vector<std::int64_t> pastedClips;
            if (paste.ok && !rangeCopy.clearsRange) {
                for (const auto &effect : edit_plan::describe(paste).effects)
                    if (effect.kind == edit_plan::EffectKind::Created)
                        for (const auto &clip : effect.after)
                            pastedClips.push_back(clip.id);
                if (pastedClips.empty() || pastedClips.size() != rangeCopy.images.size())
                    return fail("The paste did not identify every copied clip.");
            }
            if (!commitEdit(std::move(paste)))
                return false;
            if (rangeCopy.clearsRange) {
                const auto length = rangeCopy.selection.end.value - rangeCopy.selection.begin.value;
                timeSelection(targets.front(), targets.back(), at, at + length);
            } else {
                chooseClips(pastedClips);
            }
        }
        succeeded();
        return true;
    }
    case ClipCommand::Duplicate: {
        // Right after the selection, which then moves onto the copy (manual 6.9).
        if (chosen.clip != nullptr) {
            const auto id = audio_drop_detail::newClipId(*current);
            if (!commitEdit(clip_edit::prepareDuplicate(store, chosen.clip->id, id, chosen.track->id,
                                                        {0, chosen.clip->posTicks + chosen.clip->lengthTicks}, options)))
                return false;
            chooseClip(id);
        } else {
            if (!commitEdit(clip_edit::prepareDuplicateRange(store, selection, options)))
                return false;
            const auto length = to - from;
            sel.insert = sel.start = to;
            sel.end = to + length;
            sel.clip = 0;
        }
        succeeded();
        return true;
    }
    }
    return false;
}
namespace {
FadeEdit createFadesFor(const engine::Snapshot &current, const Selection &sel, const std::vector<std::int64_t> &tracks) {
    auto picked = sel.pickedClips;
    if (!picked.empty() && sel.clip != 0)
        picked.push_back(sel.clip);
    return createFades(current.tracks, tracks, sel.start, sel.end, picked);
}
} // namespace
bool AdiRootComponent::selectionCrossfades() const {
    const auto current = view_.current();
    if (!current)
        return false;
    const auto &sel = arrangement.geometry.selection;
    return createFadesFor(*current, sel, arrangement.geometry.selectedTracks(reader())).crossfade;
}
bool AdiRootComponent::createFades() {
    const auto current = view_.current();
    if (!current)
        return fail("Fades need an open project.");
    const auto &sel = arrangement.geometry.selection;
    auto edit = createFadesFor(*current, sel, arrangement.geometry.selectedTracks(reader()));
    if (!edit.refusal.empty())
        return fail(edit.refusal);
    if (!edit.crossfade)
        arrangement.startNewFadesFromChosen(edit.ops); // the fade new fades start from (sheet fades-1, 3)
    const bool committed = edit.crossfade
        ? commitEdit(clip_edit::prepareCrossfade(submitter_.store(), edit.crossfadeClips, {}, 1, edit.crossfadeRange, editRate()))
        : submitEdits(std::move(edit.ops));
    if (!committed)
        return false;
    arrangement.changed();
    return true;
}
bool AdiRootComponent::deleteFades() {
    const auto current = view_.current();
    if (!current)
        return fail("Fades need an open project.");
    const auto &sel = arrangement.geometry.selection;
    // The chosen clip and those picked with it; else the audio clips the time selection holds.
    std::vector<std::int64_t> clips;
    if (sel.clip != 0)
        clips.push_back(sel.clip);
    clips.insert(clips.end(), sel.pickedClips.begin(), sel.pickedClips.end());
    if (clips.empty() && sel.start != sel.end) {
        const auto from = std::min(sel.start, sel.end), to = std::max(sel.start, sel.end);
        for (const auto id : arrangement.geometry.selectedTracks(reader()))
            if (const auto *t = reader().findTrack(id))
                for (const auto &c : t->clips)
                    if (c && c->posTicks < to && c->posTicks + c->lengthTicks > from)
                        clips.push_back(c->id);
    }
    if (clips.empty())
        return fail("Select the clips whose fades to delete.");
    auto edit = ui::deleteFades(current->tracks, clips);
    if (!edit.refusal.empty())
        return fail(edit.refusal);
    if (!submitEdits(std::move(edit.ops)))
        return false;
    arrangement.changed();
    return true;
}
bool AdiRootComponent::canTimeCommand(int id) const {
    if (!view_.current())
        return false;
    const auto &sel = arrangement.geometry.selection;
    if (id == AppCommands::PasteTime) {
        const auto &held = commands_.clipClipboard().held;
        const auto *range = std::get_if<clip_edit::RangeCopy>(&held);
        return (std::holds_alternative<clip_edit::TimeCopy>(held) || (range && range->clearsRange)) &&
               (sel.marked || sel.start != sel.end);
    }
    if (id == AppCommands::InsertSilence && sel.marked && promptInsertSilence)
        return true;
    return sel.start != sel.end;
}
std::optional<std::pair<std::int64_t, std::int64_t>> AdiRootComponent::playbackSelection() const {
    const auto &geo = arrangement.geometry;
    const auto &sel = geo.selection;
    auto from = std::min(sel.start, sel.end);
    auto to = std::max(sel.start, sel.end);
    if (!sel.pickedClips.empty()) {
        for (const auto &track : reader().tracks())
            if (track)
                for (const auto &clip : track->clips)
                    if (clip && geo.clipSelected(clip->id)) {
                        from = std::min(from, clip->posTicks);
                        to = std::max(to, clip->posTicks + clip->lengthTicks);
                    }
    } else if (sel.clip != 0 && sel.marked && sel.insert >= from && sel.insert < to) {
        from = sel.insert;
    }
    if (from < 0 || to <= from)
        return std::nullopt;
    return std::pair{from, to};
}
bool AdiRootComponent::insertSilence(std::int64_t at, std::int64_t length) {
    if (at < 0 || length <= 0 || at > std::numeric_limits<std::int64_t>::max() - length)
        return fail("Enter a positive time in bars, beats and sixteenths.");
    if (!commitEdit(clip_edit::prepareInsertSilence(submitter_.store(), at, length,
                                                    {editRate(), edit_plan::capturePolicy(commandSettings())})))
        return false;
    auto &sel = arrangement.geometry.selection;
    sel.clip = 0;
    sel.pickedClips.clear();
    sel.insert = sel.start = at;
    sel.end = at + length;
    sel.marked = true;
    error_.clear();
    dirty_.mark(DirtySet::Status);
    commands_.manager.commandStatusChanged();
    arrangement.changed();
    return true;
}
bool AdiRootComponent::timeCommand(int id) {
    const auto current = view_.current();
    if (!current)
        return fail("The …Time commands need an open project.");
    auto &sel = arrangement.geometry.selection;
    auto &board = commands_.clipClipboard();
    auto &store = submitter_.store();
    const auto rate = editRate();
    const bool edgeFades = edit_plan::capturePolicy(commandSettings()).edgeFades; // SC-537: Create Fades on Clip Edges
    const auto from = std::max<std::int64_t>(0, std::min(sel.start, sel.end)), to = std::max(sel.start, sel.end);
    const auto length = to - from;
    if (id == AppCommands::InsertSilence && length == 0 && sel.marked && promptInsertSilence) {
        promptInsertSilence([self = SafePointer<AdiRootComponent>(this), at = sel.insert](auto answer) {
            if (self == nullptr || !answer)
                return;
            const auto snapshot = self->current();
            if (!snapshot)
                return;
            const auto duration = parseLength(*answer);
            if (!duration) {
                self->fail("Enter a positive time in bars, beats and sixteenths, such as 1.0.0.");
                return;
            }
            self->insertSilence(at, lengthTicks(at, *duration, snapshot->meters));
        });
        return true;
    }
    if (id != AppCommands::PasteTime && length <= 0)
        return fail("Select the time to act on first: drag across the lanes.");
    // The selection after an edit: a span of time on the tracks it was on, or the marker.
    const auto select = [&](std::int64_t a, std::int64_t b) {
        sel.clip = 0;
        sel.pickedClips.clear();
        sel.insert = sel.start = a;
        sel.end = b;
        sel.marked = true;
    };
    const auto done = [&] {
        error_.clear();
        dirty_.mark(DirtySet::Status);
        commands_.manager.commandStatusChanged();
        arrangement.changed();
        return true;
    };
    switch (id) {
    case AppCommands::CopyTime: {
        auto copy = clip_edit::copyTime(store, from, to, rate);
        if (!copy.ok)
            return fail(copy.error);
        commands_.setArrangementClipboard(std::move(copy));
        return done();
    }
    case AppCommands::CutTime: {
        // The copy is kept only once the cut is in.
        auto cut = clip_edit::prepareCutTime(store, from, to, rate, edgeFades);
        if (!cut.copy.ok)
            return fail(cut.copy.error);
        if (!commitEdit(std::move(cut.edit)))
            return false;
        commands_.setArrangementClipboard(std::move(cut.copy));
        select(from, from);
        return done();
    }
    case AppCommands::PasteTime: {
        // At the insert marker, or the selection's start: the copy's time is inserted there.
        const auto at = from != to ? from : sel.marked ? sel.insert : 0;
        if (board.empty())
            return fail("Copy Time first (Ctrl/Cmd+Shift+C).");
        if (const auto file = board.sourceFile(); !file.empty() && file != projectFile(store))
            return fail("The clipboard holds a copy from another project: copy again in this one.");
        if (const auto *time = std::get_if<clip_edit::TimeCopy>(&board.held)) {
            // The engine takes a Time copy only at the rate it was copied at.
            if (time->referenceRate != rate)
                return fail("The sample rate changed since the time was copied: copy it again (Ctrl/Cmd+Shift+C).");
            if (!commitEdit(clip_edit::preparePasteTime(store, *time, at, rate, edgeFades,
                                                        commands_.envelopesLocked())))
                return false;
            select(at, at + time->ticks);
            return done();
        }
        if (const auto *range = std::get_if<clip_edit::RangeCopy>(&board.held); range && range->clearsRange) {
            // A time range's material, with its length of time inserted across the whole Set first
            // (every track, the locators, the loop); the material lands on the tracks it came from.
            if (!commitEdit(clip_edit::preparePasteRange(store, *range, range->selection.tracks, {0, at}, rate, true,
                                                         edgeFades)))
                return false;
            select(at, at + (range->selection.end.value - range->selection.begin.value));
            return done();
        }
        return fail("A clip's copy has no time to paste: use Paste (Ctrl/Cmd+V), or Copy Time.");
    }
    case AppCommands::DuplicateTime: {
        if (!commitEdit(clip_edit::prepareDuplicateTime(store, from, to, rate, edgeFades, commands_.envelopesLocked())))
            return false;
        select(to, to + length);
        return done();
    }
    case AppCommands::DeleteTime: {
        if (!commitEdit(clip_edit::prepareDeleteTime(store, from, to, {rate, edit_plan::capturePolicy(commandSettings())})))
            return false;
        select(from, from);
        return done();
    }
    case AppCommands::InsertSilence:
        // The selection's length at its start (manual 6.11); the silence stays selected.
        return insertSilence(from, length);
    default:
        return false;
    }
}
bool AdiRootComponent::canReverseAudio() const {
    const auto current = view_.current();
    return current && !reverseTargets(*current, arrangement.geometry, reader()).clips.empty();
}
bool AdiRootComponent::reverseAudio() {
    const auto current = view_.current();
    if (!current)
        return fail("Reverse needs an open project.");
    const auto targets = reverseTargets(*current, arrangement.geometry, reader());
    return commitEdit(clip_edit::prepareReverse(submitter_.store(), targets.clips, targets.range,
                                                {editRate(), edit_plan::capturePolicy(commandSettings())}));
}
bool AdiRootComponent::splitAtMarker() {
    const auto current = view_.current();
    if (!current)
        return fail("Splitting needs an open project.");
    const auto &geometry = arrangement.geometry;
    auto &sel = arrangement.geometry.selection;
    const auto from = std::min(sel.start, sel.end), to = std::max(sel.start, sel.end), marker = sel.insert;
    // Clicked clips are cut at the marker. The anchor carries its own span as the selection.
    const bool clipsChosen = !sel.pickedClips.empty() || chosenClip(*current, sel).clip != nullptr;
    const bool timeSelection = from != to && !clipsChosen;
    if (!timeSelection && !sel.marked)
        return fail("Place the insert marker inside a clip to split it.");
    // Each clip and the points it is cut at, strictly inside it (Live 12 manual 6.9): a time
    // selection cuts every clip on its tracks at its edges, one clip at both of them when the
    // selection lies inside it (the two-point split); else the marker cuts the chosen clips, or with
    // no clips chosen the clips under it on the selected tracks, or on every track when
    // `editing.splitAllWithNoSelection` is on.
    std::vector<clip_edit::ClipSplit> cuts;
    std::vector<std::string> cutTracks;
    const auto inside = [](const engine::ClipNode &c, std::int64_t at) {
        return at > c.posTicks && at < c.posTicks + c.lengthTicks;
    };
    const auto selected = geometry.selectedTracks(reader());
    const bool everyTrack = !timeSelection && !clipsChosen && commands_.splitAllWithNoSelection();
    for (const auto &t : current->tracks) {
        if (!t)
            continue;
        // Every track the lanes show: not a track the project view leaves out, the returns while
        // hidden, or the Reference track while hidden (a folded group's tracks are its own, and split
        // with it).
        const bool onTrack = everyTrack ? geometry.inView(t->id)
                                        : std::find(selected.begin(), selected.end(), t->id) != selected.end();
        const auto trackName = shownName(geometry, reader(), t->id); // as its header (B13)
        for (const auto &c : t->clips) {
            if (!c)
                continue;
            if (timeSelection && onTrack) {
                const bool cutStart = inside(*c, from);
                const bool cutEnd = inside(*c, to);
                if (!cutStart && !cutEnd)
                    continue;
                cuts.push_back({c->id, {0, cutStart ? from : to}, {}});
                if (cutStart && cutEnd)
                    cuts.back().second = clip_edit::TimePoint{0, to};
            } else if (!timeSelection && (clipsChosen ? geometry.clipSelected(c->id) : onTrack) && inside(*c, marker)) {
                cuts.push_back({c->id, {0, marker}, {}});
            } else {
                continue;
            }
            cutTracks.push_back(trackName);
        }
    }
    if (cuts.empty())
        return fail(timeSelection ? "No clip crosses the time selection's edges: there is nothing to split."
                                  : "Place the insert marker inside a clip to split it.");
    auto prepared = clip_edit::prepareSplits(submitter_.store(), cuts, {editRate(), edit_plan::capturePolicy(commandSettings())});
    const auto done = static_cast<std::size_t>(std::ranges::count(prepared.edit.requests, std::string("clip.split"), &OpRequest::opType));
    const bool anchorSplit = clipsChosen && std::ranges::any_of(prepared.edit.requests, [&](const auto &request) {
        return request.targetId == sel.clip;
    });
    const auto &refused = prepared.refused;
    std::string refusal;
    if (!refused.empty()) {
        const auto first = std::find_if(cuts.begin(), cuts.end(), [&](const auto &cut) {
            return cut.clipId == refused.front().clipId;
        });
        const auto index = static_cast<std::size_t>(std::distance(cuts.begin(), first));
        refusal = "The clip on " + cutTracks.at(index) + " could not be split. " + refused.front().error;
        if (refused.size() > 1)
            refusal += " Other clips skipped: " + std::to_string(refused.size() - 1) + ".";
    }
    if (!prepared.edit.ok && done == 0 && !refusal.empty())
        return fail(std::move(refusal));
    if (!commitEdit(std::move(prepared.edit)))
        return false;

    // Chosen clips keep their identities as the left pieces. A time selection
    // in one track selects the piece cut out when both edges were inside it.
    if (anchorSplit) {
        sel.start = from;
        sel.end = marker;
    } else if (timeSelection) {
        sel.clip = 0;
        if (selected.size() == 1 && selected.front() == sel.track)
            if (const auto after = view_.current())
                if (const auto *t = track_edits_detail::find(after->tracks, sel.track))
                    for (const auto &c : t->clips)
                        if (c && c->posTicks == from && c->posTicks + c->lengthTicks == to)
                            sel.clip = c->id;
    }

    arrangement.changed();
    if (!refusal.empty() || done > 1) {
        auto message = std::to_string(done) + (done == 1 ? " clip split" : " clips split") + " in one undo step.";
        if (!refusal.empty())
            message += " " + refusal;
        say(std::move(message));
    }
    return true;
}
bool AdiRootComponent::edited(const SubmitResult &result, const RackAutoSelect::Switches *copiedRacks) {
    if (!result)
        return fail(result.error);
    // Publish only committed IDs, before the document follows the edit.
    if (copiedRacks)
        for (const auto &[id, on] : *copiedRacks)
            persistence_.rackAutoSelect().set(id, on);
    arrangement.followPaused = true; // an edit pauses Follow (§6.2)
    if (afterEdit)
        afterEdit();
    refreshHistoryControls();
    commands_.manager.commandStatusChanged();
    error_.clear();
    dirty_.mark(DirtySet::All);
    return true;
}
void AdiRootComponent::say(std::string message) {
    if (onStatusMessage && !message.empty() && message != error_)
        onStatusMessage(message);
    if (!message.empty()) {
        saidSinceViewSave_ = true;
        if (persistDeferred_)
            keepStatusOnFlush_ = true;
    }
    error_ = std::move(message);
    dirty_.mark(DirtySet::Status);
}
bool AdiRootComponent::canRenderTrack(TrackRenderAction action, const engine::TrackNode &track) const {
    if (!trackRenderDocument_ || trackRenderDocument_->store().readOnly() || track.frozenByGroup != 0)
        return false;
    const bool regular = track.kind == "audio" || isMidiTrack(track);
    const bool cached = track.frozen && track.freezeMediaId &&
                        (track.freezeMode == "wet" || track.freezeMode == "group");
    const bool running = trackRenderDocument_->trackRenderRunning();
    switch (action) {
    case TrackRenderAction::Freeze:
        if (!regular || track.frozen || running)
            return false;
        break;
    case TrackRenderAction::Unfreeze:
        if (!regular || !track.frozen)
            return false;
        break;
    case TrackRenderAction::BounceToNewTrack:
        if ((!regular && track.kind != "group") || (track.frozen && !cached) || running)
            return false;
        break;
    case TrackRenderAction::BounceInPlace:
        if (!regular || (track.frozen && !cached) || running)
            return false;
        break;
    }
    SQLite::Statement state(trackRenderDocument_->store().db(),
                            "SELECT locked FROM tracks WHERE id=?");
    state.bind(1, track.id);
    if (!state.executeStep() || state.getColumn(0).getInt() != 0)
        return false;
    if (action == TrackRenderAction::BounceInPlace && !track.frozen) {
        SQLite::Statement incoming(trackRenderDocument_->store().db(),
                                   "SELECT 1 FROM routing WHERE dst_kind='track' AND dst_id=? "
                                   "AND kind IN ('main','send') LIMIT 1");
        incoming.bind(1, track.id);
        return !incoming.executeStep();
    }
    return true;
}
void AdiRootComponent::addTrackRenderItems(juce::PopupMenu &menu, std::int64_t id) {
    const auto current = view_.current();
    const auto *track = current ? current->findTrack(id) : nullptr;
    if (track == nullptr)
        return;
    const bool regular = track->kind == "audio" || isMidiTrack(*track);
    if (!regular && track->kind != "group")
        return;
    menu.addSeparator();
    const juce::Component::SafePointer<AdiRootComponent> safe(this);
    const auto add = [&](const char *name, TrackRenderAction action) {
        menu.addItem(name, canRenderTrack(action, *track), false, [safe, action, id] {
            if (safe)
                safe->renderTrack(action, id);
        });
    };
    if (regular) {
        if (track->frozen)
            add("Unfreeze Track", TrackRenderAction::Unfreeze);
        else
            add("Freeze Track", TrackRenderAction::Freeze);
    }
    const auto range = renderSelection(true);
    const bool selected = range && std::find(range->tracks.begin(), range->tracks.end(), id) != range->tracks.end();
    menu.addItem("Bounce to New Track", selected, false, [safe, id] {
        if (safe)
            safe->renderTrack(TrackRenderAction::BounceToNewTrack, id);
    });
    if (regular)
        add("Bounce Track in Place", TrackRenderAction::BounceInPlace);
}
bool AdiRootComponent::renderTrack(TrackRenderAction action, std::int64_t id) {
    const auto current = view_.current();
    const auto *track = current ? current->findTrack(id) : nullptr;
    if (track == nullptr || !canRenderTrack(action, *track))
        return fail("That track is no longer available for this command.");
    bool ok = false;
    std::string renderStatus;
    switch (action) {
    case TrackRenderAction::Freeze:
        ok = trackRenderDocument_->freezeTrack(id);
        renderStatus = "Freezing track...";
        break;
    case TrackRenderAction::Unfreeze:
        ok = trackRenderDocument_->unfreezeTrack(id);
        break;
    case TrackRenderAction::BounceToNewTrack: {
        const auto range = renderSelection(true);
        if (!range || std::find(range->tracks.begin(), range->tracks.end(), id) == range->tracks.end())
            return false;
        ok = trackRenderDocument_->bounceSelection(*range, arrangement.geometry.selectedClips());
        renderStatus = "Bouncing to a new track...";
        break;
    }
    case TrackRenderAction::BounceInPlace:
        ok = trackRenderDocument_->bounceTrackInPlace(id);
        if (!track->frozen)
            renderStatus = "Bouncing track in place...";
        break;
    }
    if (!ok)
        return fail(trackRenderDocument_->error());
    say(std::move(renderStatus));
    return true;
}
void AdiRootComponent::sayStaleAddMenu() {
    say("This Add menu is out of date. Reopen it and try again.");
}
juce::String AdiRootComponent::selectionText() const {
    // Live's Status Bar: the insert marker with its time, or the time selection.
    // Positions and lengths in the project's meters (#299).
    const auto &s = arrangement.geometry.selection;
    const auto &meters = reader_->meters();
    // With notes, or time, selected in the Note Editor, the Status Bar reads them (manual 3.2).
    if (state_.clipView && clipView.midi())
        if (const auto text = clipView.notes.statusText(meters); text.isNotEmpty())
            return text;
    auto where = [&meters](std::int64_t tick) {
        const auto at = barPosition(tick, meters);
        return juce::String(at.bar) + "." + juce::String(at.beat) + "." + juce::String(at.sixteenth);
    };
    const auto *tempo = reader_->tempo();
    const auto timeAt = [tempo](std::int64_t tick) { return tempo ? tempo->ticksToSeconds(tick) : 0.; };
    const auto seconds = [](double elapsed) {
        const auto ms = static_cast<std::int64_t>(std::llround(elapsed * 1000.));
        return juce::String(ms / 60000) + ":" + juce::String(ms / 1000 % 60).paddedLeft('0', 2) + ":" +
               juce::String(ms % 1000).paddedLeft('0', 3);
    };
    const auto &take = arrangement.takeSelection;
    const auto start = take ? take->start : s.start;
    const auto end = take ? take->end : s.end;
    if (start != end) {
        const auto a = std::min(start, end), b = std::max(start, end);
        const auto length = barSpan(a, b - a, meters);
        return "Time Selection   Start: " + where(a) + "   End: " + where(b) + "   Length: " +
               juce::String(length.bar) + "." + juce::String(length.beat) + "." +
               juce::String(length.sixteenth) + "   (Duration: " + seconds(timeAt(b) - timeAt(a)) + ")";
    }
    const auto insert = s.marked ? s.insert : 0;
    const auto offGrid = arrangement.geometry.snap(insert, false) != insert;
    const auto *snapshot = reader_->get();
    const auto format = snapshot ? snapshot->timeRulerFormat.value_or(0) : 0;
    return "Insert Mark " + where(insert) + (offGrid ? "+ (Time: " : " (Time: ") +
           juce::String(timeRulerText(timeAt(insert), format, true)) + ")";
}
bool AdiRootComponent::recordingHoldsHistory() const {
    return kHoldHistoryUntilArrangementTakeLands && (isRecording() || (landingRecording && landingRecording()));
}
std::pair<std::string, bool> AdiRootComponent::historyCommandInfo(bool redo) const {
    const std::string verb = redo ? "Redo" : "Undo";
    if (recordingHoldsHistory())
        return {verb, false};
    if (infoTextChanged())
        return redo ? std::pair{"Nothing to " + verb, false} : std::pair{verb + " Edit Info Text", true};
    // A held knob edit is the step Undo takes back: its own label once committed, the verb meanwhile.
    if (clipView.hasMarkerDrag() || clipView.hasToolPreview() || editHeld())
        return redo ? std::pair{"Nothing to " + verb, false} : std::pair{verb, true};
    const auto step = redo ? submitter_.nextRedo() : submitter_.nextUndo();
    if (!canUndo(redo))
        return {"Nothing to " + verb, false};
    return {step && !step->label.empty() ? verb + " " + step->label : verb, true};
}
bool AdiRootComponent::fail(std::string message) {
    say(std::move(message));
    return false;
}
bool AdiRootComponent::toggle(Panel p) {
    const auto previous = state_.panels;
    const auto *g = state_.panels.find(p);
    if (p == Panel::Browser && !g->collapsed && !commitInfoText())
        return false;
    if (auto refusal = state_.panels.setCollapsed(p, !g->collapsed, getWidth()))
        return fail(refusal.message);
    if (!persist()) {
        state_.panels = previous;
        return fail(error_);
    }
    return true;
}
bool AdiRootComponent::insertTrack(bool midi, std::optional<std::int64_t> after) {
    // Live inserts after the selected track and selects the new one. The id is the
    // payload's, never SQLite's (ADR-0021), and it comes from the CURRENT cell: an
    // action lands on the project as it is now, not on this window's last frame. In the selected
    // track's group, right after it; the tracks after it move down one, in the same step.
    const auto current = view_.current();
    if (!current)
        return fail("Inserting a track needs an open project.");
    // The new id from one `RowIds` (DF-E16): past every track and every id a remark still holds.
    RowIds ids(submitter_.store().db());
    const auto forSong = recordingDefaultsFor(submitter_.store(), commands_.recordingDefaults());
    auto edit = ::adi::ui::insertTrack(current->tracks, after.value_or(arrangement.geometry.selection.track), midi,
                                       &forSong, ids.next("tracks"));
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    // Its own colour in the same step (ADR-0211 d2): the others keep theirs.
    colourNewTrack(submitter_.store().db(), edit.ops, [this](std::int64_t t) { return arrangement.colourIndex(t); });
    edit.ops.front().selBefore = session_.advisory();
    const auto result = submitNewTrack ? submitNewTrack(std::move(edit.ops)) : submitter_.submit(std::move(edit.ops));
    if (!result)
        return fail(result.error);
    arrangement.followPaused = true;
    arrangement.revealTrack = edit.select; // in sight on the next frame, not under the foot
    arrangement.geometry.selection.track = edit.select;
    arrangement.geometry.selection.toTrack = 0;
    arrangement.geometry.selection.picked.clear();
    arrangement.geometry.selection.clearMaterial();
    publishSelection();
    focusIfShowing(arrangement.headers);
    if (afterEdit)
        afterEdit();
    error_.clear();
    resized();
    return true;
}
bool AdiRootComponent::insertMidiClips(const std::vector<std::int64_t> &tracks, std::int64_t start, std::int64_t end) {
    // From the CURRENT cell (ADR-0201); the batch is one undo step, and the first new clip is selected.
    const auto current = view_.current();
    if (!current)
        return fail("Inserting a clip needs an open project.");
    auto edit = ::adi::ui::insertMidiClips(*current, tracks, start, end);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (!submitEdits(std::move(edit.ops)))
        return false;
    auto &sel = arrangement.geometry.selection;
    sel.track = edit.select;
    sel.toTrack = 0;
    sel.picked.clear();
    sel.clip = edit.clip;
    sel.pickedClips.clear();
    sel.start = start;
    sel.end = end;
    publishSelection();
    return true;
}
bool AdiRootComponent::insertReturnTrack(std::int64_t group) {
    // From the CURRENT cell (ADR-0201); the ops, the place and the letter are
    // `adi::ui::insertReturnTrack`'s, one undo step.
    const auto current = view_.current();
    if (!current)
        return fail("Inserting a return needs an open project.");
    RowIds ids(submitter_.store().db()); // DF-E16: never an id a remark still holds
    auto context = group;
    if (group == 0) {
        const auto *selected = current->findTrack(arrangement.geometry.selection.track);
        if (selected && selected->kind == "return") {
            context = selected->id;
            group = selected->parent;
        }
    }
    auto edit = ::adi::ui::insertReturnTrack(current->tracks, context, ids.next("tracks"));
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    const auto id = edit.select;
    edit.ops.front().selBefore = session_.advisory();
    colourNewTrack(submitter_.store().db(), edit.ops, [this](std::int64_t t) { return arrangement.colourIndex(t); }); // ADR-0211 d2
    // The tracks' sends to it, fully down, in the same step, so a first drag is heard (walk-A A10).
    const std::string stepLabel = edit.ops.front().label;
    for (auto &send : newReturnSends(*current, id, group, stepLabel.c_str()))
        edit.ops.push_back(std::move(send));
    const auto result = submitter_.submit(std::move(edit.ops));
    if (!result)
        return fail(result.error);
    arrangement.followPaused = true;
    if (state_.hideReturns) {
        state_.hideReturns = false;
        persist();
        namesBar.returns.setToggleState(true, juce::dontSendNotification);
    }
    arrangement.geometry.selection.track = id;
    arrangement.geometry.selection.toTrack = 0;
    arrangement.geometry.selection.picked.clear();
    arrangement.geometry.selection.clip = 0;
    arrangement.geometry.selection.pickedClips.clear();
    publishSelection();
    arrangement.applyView();
    return true;
}
bool AdiRootComponent::deleteTrack() {
    const SnapshotReader current(view_.current());
    const auto &geometry = arrangement.geometry;
    const auto selected = geometry.selectedTracks(current);
    if (selected.empty())
        return fail("Select a track to delete.");
    std::vector<OpRequest> requests;
    for (const auto id : selected) {
        const auto *track = current.findTrack(id);
        if (track == nullptr)
            return fail("A selected track is gone.");
        if (track->kind == "master")
            return fail("The Main track cannot be deleted.");
        // Deleting a group also removes its descendants.
        bool covered = false;
        auto parentId = track->parent;
        for (std::size_t depth = 0; parentId != 0 && depth < current.tracks().size(); ++depth) {
            if (std::find(selected.begin(), selected.end(), parentId) != selected.end()) {
                covered = true;
                break;
            }
            const auto *parent = current.findTrack(parentId);
            parentId = parent != nullptr ? parent->parent : 0;
        }
        if (!covered)
            requests.push_back(track_edits_detail::op("track.delete", {{"id", id}}, "Delete Track"));
    }
    if (requests.empty())
        return false;
    // The capture below reads only these tracks' plug-ins and ends no mixer drag. A mapped knob still
    // turning lands first, so Undo brings a deleted track back with the value it was heard at.
    settleRemoteMidi();
    std::string error;
    if (beforeDeleteTrack && !beforeDeleteTrack(selected, error))
        return fail(std::move(error));

    // A second Delete can arrive before the next frame refreshes the presented order.
    TrackOrder freshOrder;
    const auto *order = &geometry.order;
    if (!order->fits(current)) {
        std::vector<TrackRow> trackRows;
        rowsFromSnapshot(current, trackRows);
        freshOrder.build(current, trackRows);
        order = &freshOrder;
    }
    const auto &places = order->places();
    const auto first = std::ranges::find_if(places, [&](const TrackPlace &place) {
        return std::ranges::find(selected, place.id) != selected.end();
    });
    // Capture the neighbouring visible rows before submitting, in case afterEdit redraws the view.
    std::vector<std::int64_t> neighbours;
    if (first != places.end()) {
        const auto addNeighbour = [&](const TrackPlace &place) {
            if (!place.main && place.foot() == first->foot() && geometry.shown(place.id))
                neighbours.push_back(place.id);
        };
        std::for_each(std::next(first), places.end(), addNeighbour);
        std::for_each(std::make_reverse_iterator(first), places.rend(), addNeighbour);
    }
    if (!submitEdits(std::move(requests)))
        return false;
    const SnapshotReader updated(view_.current());
    // Group deletion can remove descendants that were never individually selected.
    const auto next = std::ranges::find_if(neighbours, [&](std::int64_t id) { return updated.findTrack(id) != nullptr; });
    auto &selection = arrangement.geometry.selection;
    selection.track = next == neighbours.end() ? 0 : *next;
    selection.toTrack = 0;
    selection.picked.clear();
    selection.clearMaterial();
    publishSelection();
    return true;
}
bool AdiRootComponent::dropMidiFiles(const std::vector<std::pair<std::string, std::string>> &files,
                                     std::int64_t track, std::int64_t position, bool separate,
                                     std::vector<OpRequest> *audio) {
    const auto current = view_.current();
    if (!current || files.empty())
        return fail("Choose a MIDI file to import.");
    if (const auto *target = track != 0 ? current->findTrack(track) : nullptr;
        target && (target->frozen || target->frozenByGroup != 0))
        return fail(target->frozenByGroup != 0 ? "Unfreeze the group before importing MIDI."
                                               : "Unfreeze the track before importing MIDI.");
    const char *label = "Import MIDI File";
    // SC-567: an empty audio track becomes a MIDI track in the import's own batch.
    auto kindChange = track != 0 ? kindChangeFor(submitter_.store(), *current, track, true, label)
                                 : std::vector<OpRequest>{};
    if (!kindChange)
        return fail("Drop the MIDI file on a MIDI track, an empty audio track or below the tracks.");
    constexpr std::int64_t limit = std::int64_t{1} << 50;
    try {
        auto &store = submitter_.store();
        CommitOptions options;
        options.expectHead.emplace(OpJournal(store).headSeq());
        // Imported clips and any split survivors share the same ID allocator.
        clip_edit::CopyIds ids(store.db());
        RowIds trackIds(store.db());
        std::vector<OpRequest> batch;
        edit_plan::detail::PlacementBatch overlaps;
        const auto existingTrack = track;
        std::vector<std::int64_t> destinations, replacedTracks;
        const SnapshotReader snapshot(current);
        if (existingTrack != 0) {
            std::vector<TrackRow> rows;
            rowsFromSnapshot(snapshot, rows);
            TrackOrder order;
            order.build(snapshot, rows);
            const auto &places = order.places();
            auto first = std::ranges::find(places, existingTrack, &TrackPlace::id);
            for (; first != places.end(); ++first) {
                const auto &candidate = *current->tracks[first->at];
                if (first->id == existingTrack ||
                    (isMidiTrack(candidate) && !candidate.frozen && candidate.frozenByGroup == 0))
                    destinations.push_back(first->id);
            }
        }
        auto existingDestinations = destinations.size();
        std::int64_t clearUntil = 0;
        auto tracks = current->tracks;
        // DF-E108: the audio part of this drag is ready but not yet in the store.
        // Reserve its new clips (including split survivors) and include new audio
        // tracks when placing MIDI tracks ahead of the returns.
        if (audio) {
            for (const auto &request : *audio) {
                const auto &p = request.payload;
                if (request.opType == "track.create") {
                    auto added = std::make_shared<engine::TrackNode>();
                    added->id = p.at("id").get<std::int64_t>();
                    added->kind = "audio";
                    added->indexInParent = p.at("index").get<std::int64_t>();
                    trackIds.reserve("tracks", added->id);
                    tracks.push_back(std::move(added));
                }
                if (request.opType == "clip.create")
                    ids.reserve("clips", p.at("id").get<std::int64_t>());
                if (const auto changes = p.find("changes"); changes != p.end())
                    for (const auto &row : *changes)
                        if (row.at("table") == "clips")
                            ids.reserve("clips", row.at("id").get<std::int64_t>());
            }
        }
        auto insertAfter = track;
        std::size_t fileIndex = 0;
        const auto forSong = recordingDefaultsFor(store, commands_.recordingDefaults());
        auto newTrack = [&]() {
            auto made = ::adi::ui::insertTrack(tracks, insertAfter, true, &forSong, trackIds.next("tracks"));
            for (auto &request : made.ops) {
                if (request.opType == "track.create") {
                    const auto &fileName = files[fileIndex].second;
                    if (existingTrack == 0 && !fileName.empty()) request.payload["name"] = fileName;
                    auto added = std::make_shared<engine::TrackNode>();
                    added->id = made.select;
                    added->kind = "midi";
                    const auto &parent = request.payload.at("parent");
                    added->parent = parent.is_null() ? 0 : parent.get<std::int64_t>();
                    added->indexInParent = request.payload.at("index").get<std::int64_t>();
                    tracks.push_back(std::move(added));
                } else if (request.opType == "track.reorder") {
                    const auto id = request.payload.at("id").get<std::int64_t>();
                    for (auto &existing : tracks)
                        if (existing != nullptr && existing->id == id) {
                            auto ordered = std::make_shared<engine::TrackNode>(*existing);
                            ordered->indexInParent = request.payload.at("index").get<std::int64_t>();
                            existing = std::move(ordered);
                            break;
                        }
                }
                request.label = label;
                batch.push_back(std::move(request));
            }
            insertAfter = made.select;
            return made.select;
        };
        std::int64_t firstTrack = 0, firstClip = 0, firstLength = 0;
        position = std::max<std::int64_t>(0, position);
        auto at = position;
        for (; fileIndex < files.size(); ++fileIndex) {
            const auto &[path, name] = files[fileIndex];
            const auto first = separate ? position : at;
            const auto midi = interchange::readMidiClipFile(media::pathFromUtf8(path), meterAt(first, snapshot.meters()));
            if (!midi.error.empty())
                return fail(midi.error);
            if (separate && fileIndex > 0) {
                destinations.clear();
                existingDestinations = 0;
            }
            std::int64_t longest = 0;
            for (std::size_t channelTrack = 0; channelTrack < midi.tracks.size(); ++channelTrack) {
                const auto &source = midi.tracks[channelTrack];
                if (channelTrack == destinations.size())
                    destinations.push_back(newTrack());
                const auto on = destinations[channelTrack];
                insertAfter = on;
                if (first > limit || source.length > limit - first)
                    return fail("The MIDI file extends past the Arrangement time range.");
                const auto clip = ids.next("clips");
                batch.push_back(interchange::createImportedMidiClip(ids, source, on, clip, first, source.name));
                if (channelTrack < existingDestinations) {
                    if (channelTrack == replacedTracks.size()) replacedTracks.push_back(on);
                    const auto end = first + source.length;
                    overlaps.clear.push_back({{on, std::nullopt}, {first, end}});
                    clearUntil = std::max(clearUntil, end);
                }
                longest = std::max(longest, source.length);
                if (firstClip == 0) {
                    firstTrack = on;
                    firstClip = clip;
                    firstLength = source.length;
                }
            }
            at = first + longest;
        }
        if (!overlaps.clear.empty()) {
            // Replace only the landed spans on the existing main lane. Track
            // automation stays where it was, as for a recording.
            auto scope = edit_plan::materialScope(replacedTracks, edit_plan::PlacementClock::Ticks,
                                                   {position, clearUntil});
            scope.domains = edit_plan::Domains::Clips;
            edit_plan::Options placement{editRate(), {}};
            placement.policy.automationFollowsClips = false;
            auto splice = edit_plan::detail::prepareCaptured(store, scope, std::move(overlaps), placement, ids, label);
            if (!splice.ok)
                return fail(splice.error);
            batch.insert(batch.begin(), std::make_move_iterator(splice.requests.begin()),
                         std::make_move_iterator(splice.requests.end()));
        }
        batch.insert(batch.begin(), kindChange->begin(), kindChange->end());
        if (audio) {
            audio->insert(audio->end(), std::make_move_iterator(batch.begin()), std::make_move_iterator(batch.end()));
            for (auto &request : *audio) request.label = "Import Audio and MIDI";
            return true;
        }
        batch.front().selBefore = session_.advisory();
        if (!edited(submitter_.commitPrepared(batch, [&](Store &destination, Actor) {
                return OpJournal(destination).commit(batch, options);
            })))
            return false;
        auto &selection = arrangement.geometry.selection;
        selection.track = firstTrack;
        selection.toTrack = 0;
        selection.clip = firstClip;
        selection.start = position;
        selection.end = position + firstLength;
        selection.picked.clear();
        selection.pickedClips.clear();
        arrangement.revealTrack = firstTrack;
        publishSelection();
        browser.focusInsertedClip();
        return true;
    } catch (const std::exception &exception) {
        return fail(exception.what());
    }
}
std::int64_t AdiRootComponent::midiClipForExport() const noexcept {
    const auto &selection = arrangement.geometry.selection;
    if (selection.clip == 0 || std::any_of(selection.pickedClips.begin(), selection.pickedClips.end(),
                                          [&](auto clip) { return clip != selection.clip; }))
        return 0;
    const auto current = view_.current();
    if (!current)
        return 0;
    const auto matches = [&](const auto &clip) { return clip != nullptr && !clip->audio && clip->id == selection.clip; };
    for (const auto &track : current->tracks)
        if (track != nullptr && isMidiTrack(*track) &&
            (std::any_of(track->clips.begin(), track->clips.end(), matches) ||
             std::any_of(track->takeClips.begin(), track->takeClips.end(), matches)))
            return selection.clip;
    return 0;
}
bool AdiRootComponent::canQuantizeArrangement() const noexcept {
    const auto snapshot = view_.current();
    if (!snapshot)
        return false;
    const auto selectedMidi = [&](const auto &clip) {
        return clip && !clip->audio && arrangement.geometry.clipSelected(clip->id);
    };
    return std::ranges::any_of(snapshot->tracks, [&](const auto &track) {
        return track && isMidiTrack(*track) && !track->frozen && track->frozenByGroup == 0 &&
               (std::ranges::any_of(track->clips, selectedMidi) || std::ranges::any_of(track->takeClips, selectedMidi));
    });
}
bool AdiRootComponent::quantizeArrangement(QuantizeSettings settings) {
    if (!canQuantizeArrangement())
        return fail("Select a MIDI clip or its notes to use Quantize.");
    const auto snapshot = view_.current();
    const auto grid = clipView.quantizeGrid(true);
    std::vector<OpRequest> batch;
    for (const auto id : arrangement.geometry.selectedClips()) {
        const auto read = engine::readClipDetails(editStore(), id);
        if (!read.clip) {
            if (!read.error.empty())
                return fail(read.error);
            continue;
        }
        if (read.clip->kind != "midi")
            continue;
        if (const auto *track = snapshot ? snapshot->findTrack(read.clip->trackId) : nullptr;
            !track || !isMidiTrack(*track) || track->frozen || track->frozenByGroup != 0)
            continue;
        auto edit = withOverlaps(*read.clip, quantizeNotes(*read.clip, {}, grid, ClipWindow::of(*read.clip).toSource(0), settings));
        if (!edit.refusal.empty())
            return fail(std::move(edit.refusal));
        for (auto &operation : edit.ops)
            batch.push_back(std::move(operation));
    }
    return batch.empty() || submitEdits(std::move(batch));
}
bool AdiRootComponent::dropAudio(const std::string &utf8Path, std::int64_t track, std::int64_t pos,
                                 const std::string &name) {
    return dropAudioFiles({{utf8Path, name}}, track, pos, false);
}
bool AdiRootComponent::dropMediaPaths(const juce::StringArray &files, std::int64_t track, std::int64_t pos,
                                      bool separate, bool lane) {
    if (files.isEmpty())
        return false;
    if (browser.dropLibraryFile(files, track, pos))
        return true;
    juce::StringArray audio;
    std::vector<std::pair<std::string, std::string>> midi;
    for (const auto &path : files) {
        // The name through std::filesystem, as for audio: a path written with forward slashes would
        // otherwise name the clip with the whole path on Windows.
        if (isMidiFileDrop(path))
            midi.emplace_back(path.toStdString(), media::pathUtf8(media::pathFromUtf8(path.toStdString()).stem()));
        else
            audio.add(path);
    }
    const auto current = view_.current();
    const auto *target = current && track != 0 ? current->findTrack(track) : nullptr;
    const bool onMidi = target != nullptr && isMidiTrack(*target);
    if (audio.isEmpty())
        return dropMidiFiles(midi, track, pos, separate);
    // Let the audio prompt and worker finish before publishing either half.
    AppendMidi appendMidi;
    if (!midi.empty())
        appendMidi = [owner = juce::Component::SafePointer<AdiRootComponent>(this),
                      filesToAdd = std::move(midi), targetTrack = onMidi ? track : 0, pos, separate](auto &batch) {
            return owner && owner->dropMidiFiles(filesToAdd, targetTrack, pos, separate, batch.empty() ? nullptr : &batch);
        };
    return dropAudioPaths(audio, appendMidi && onMidi ? 0 : track, pos, separate, lane, appendMidi);
}
bool AdiRootComponent::dropAudioPaths(const juce::StringArray &paths, std::int64_t track, std::int64_t pos,
                                     bool separate, bool lane, const AppendMidi &appendMidi) {
    if (paths.isEmpty())
        return false;
    std::vector<std::pair<std::string, std::string>> files;
    // The clip's name is the file's name without its ending. Read through std::filesystem: a path
    // can arrive written with forward slashes (ADI's own Browser hands them so), and on Windows an
    // unchecked juce::File takes such a path whole for the name.
    for (const auto &path : paths) {
        const auto utf8 = path.toStdString();
        files.emplace_back(utf8, media::pathUtf8(media::pathFromUtf8(utf8).stem()));
    }
    return dropAudioFiles(files, track, pos, separate, lane, appendMidi);
}
bool AdiRootComponent::sampleInstrumentTarget(std::int64_t track) const {
    const auto current = view_.current();
    const auto *target = current ? current->findTrack(track) : nullptr;
    return target && isMidiTrack(*target);
}
bool AdiRootComponent::loadSampleAsInstrument(std::int64_t track, const std::filesystem::path &path) {
    if (!sampleInstrumentTarget(track))
        return fail("Choose a MIDI track to load the sample as an instrument.");
    if (importing_ || importPrompt_ || capturing_)
        return fail("Finish the current import before loading another sample.");
    if (!loadSampleInstrument)
        return fail("Loading a sample as an instrument needs the application.");
    std::string why;
    if (!loadSampleInstrument(track, path, why))
        return fail(why.empty() ? "The sample could not be loaded as an instrument." : std::move(why));
    say({});
    return true;
}
bool AdiRootComponent::dropAudioFiles(const std::vector<std::pair<std::string, std::string>> &files,
                                      std::int64_t track, std::int64_t pos, bool separate, bool lane, const AppendMidi &appendMidi) {
    // Where it lands is checked before anything is asked or read.
    const auto current = view_.current();
    if (!current)
        return fail("Dropping audio needs an open project.");
    if (const auto *target = track != 0 ? current->findTrack(track) : nullptr;
        target && (target->frozen || target->frozenByGroup != 0))
        return fail(target->frozenByGroup != 0 ? "Unfreeze the group before dropping audio."
                                               : "Unfreeze the track before dropping audio.");
    // ADR-0283 d2: on an Arrangement lane an empty MIDI track becomes an audio track (SC-567); a
    // MIDI track holding anything, or one dropped on elsewhere, makes an instrument (SC-283).
    if (const auto *target = current->findTrack(track);
        target && isMidiTrack(*target) && !(lane && kindChangeFor(submitter_.store(), *current, track, false, ""))) {
        if (files.size() != 1)
            return fail("Drop one sample at a time to make an instrument.");
        return loadSampleAsInstrument(track, media::pathFromUtf8(files.front().first));
    }
    if (auto refusal = audioDropRefusal(*current, track); !refusal.empty())
        return fail(std::move(refusal));
    if (importing_ || capturing_)
        return fail("The last drop is still being imported.");
    if (importPrompt_)
        return fail("Answer the import prompt first.");
    // ADI's prompt (E5) while `editing.importOptions` asks and the import with choices is wired;
    // else the last choices.
    const auto last = importChoicesFrom(commands_.settings());
    if (importMaterial && importAsks(commands_.settings())) {
        importPrompt_ = std::make_unique<ImportPrompt>(
            files.size(), last,
            [this, files, track, pos, separate, appendMidi, fromList = browser.list.hasKeyboardFocus(true)](
                std::optional<ImportChoices> answer, bool stopAsking) {
                // The prompt goes once it is answered (deleted after its own click returns); the drop
                // goes on with its choices.
                if (importPrompt_) {
                    const bool returnToList = fromList && importPrompt_->hasKeyboardFocus(true);
                    removeChildComponent(importPrompt_.get());
                    juce::MessageManager::callAsync([prompt = std::shared_ptr<ImportPrompt>(importPrompt_.release())] {});
                    if (returnToList)
                        focusIfShowing(browser.list);
                }
                if (!answer) {
                    say("Nothing imported.");
                    return;
                }
                // The track may have gone while the prompt was open: the drop's own refusal.
                if (!view_.current()) {
                    fail("Dropping audio needs an open project.");
                    return;
                }
                if (auto refusal = audioDropRefusal(*view_.current(), track); !refusal.empty()) {
                    fail(std::move(refusal));
                    return;
                }
                std::string why;
                const bool kept = keepImportChoices(commands_.writableSettings(), *answer, why,
                                                    juce::Time::currentTimeMillis() * 1000, stopAsking);
                dropWithChoices(files, track, pos, separate, *answer, appendMidi);
                if (!kept) {
                    const auto warning = "The import's choices were used but not saved: " + why;
                    if (importing_)
                        *importing_ = warning;
                    else
                        say(warning);
                }
            });
        addAndMakeVisible(*importPrompt_);
        importPrompt_->setBounds(getLocalBounds().withSizeKeepingCentre(380, 184));
        importPrompt_->toFront(true);
        return true;
    }
    return dropWithChoices(files, track, pos, separate, last, appendMidi);
}
bool AdiRootComponent::dropWithChoices(const std::vector<std::pair<std::string, std::string>> &files,
                                       std::int64_t track, std::int64_t pos, bool separate,
                                       const ImportChoices &choices, const AppendMidi &appendMidi) {
    if (!choices.any() || !importMaterial)
        return dropPlain(files, track, pos, separate, appendMidi);
    if (files.empty())
        return fail("Drop an audio file.");
    importing_.emplace();
    say(files.size() == 1 ? "Importing " + files.front().second + "..."
                          : "Importing " + std::to_string(files.size()) + " audio files...");
    const bool started = importMaterial(files, track, pos, separate, choices, appendMidi, [this](std::int64_t clip,
                                                                                      std::int64_t on,
                                                                                      const std::string &why) {
        finishImport(clip, on, clip == 0 && why.empty() ? "The files were not imported." : why);
    });
    if (!started && importing_)
        finishImport(0, 0, "The last import is still being prepared. Drop the files again when it ends.");
    return true;
}
void AdiRootComponent::finishImport(std::int64_t first, std::int64_t onTrack, const std::string &why) {
    if (!importing_)
        return;
    std::string message = why;
    if (!importing_->empty())
        message += (message.empty() ? "" : " ") + *importing_;
    importing_.reset();
    if (first != 0) {
        // The first clip selected, as a click on it selects it.
        auto &sel = arrangement.geometry.selection;
        sel.track = onTrack;
        sel.toTrack = 0;
        sel.picked.clear();
        sel.clip = first;
        sel.pickedClips.clear();
        if (const auto now = view_.current())
            if (const auto *t = now->findTrack(onTrack))
                for (const auto &c : t->clips)
                    if (c->id == first) {
                        sel.start = c->posTicks;
                        sel.end = c->posTicks + c->lengthTicks;
                    }
        publishSelection();
        browser.focusInsertedClip();
    }
    if (!message.empty())
        say(message);
    else
        error_.clear();
    dirty_.mark(DirtySet::Status);
}
bool AdiRootComponent::dropPlain(const std::vector<std::pair<std::string, std::string>> &files,
                                 std::int64_t track, std::int64_t pos, bool separate, const AppendMidi &appendMidi) {
    // The batch is built from the CURRENT cell.
    if (captureAudio) {
        // SC-377: the files are read (hashed, decoded) on the app's worker; the window stays alive, says
        // what it reads, and Esc cancels. The batch lands as before, one undo step, when they are read --
        // unless the project changed meanwhile, when the ids captured may be another row's.
        std::vector<std::string> unique;
        for (const auto &[path, name] : files)
            if (std::find(unique.begin(), unique.end(), path) == unique.end())
                unique.push_back(path);
        const auto generation = view_.generation();
        const auto safe = juce::Component::SafePointer<AdiRootComponent>(this);
        const bool started = captureAudio(unique, [safe, files, track, pos, separate, unique, generation, appendMidi](
                                                      std::vector<CapturedFile> captured, const std::string &why) {
            if (!safe)
                return;
            safe->capturing_ = false;
            if (!why.empty()) {
                safe->say(why == "Cancelled." ? std::string("Nothing imported.") : why);
                return;
            }
            if (safe->view_.generation() != generation || captured.size() != unique.size()) {
                safe->fail("The project changed while the files were read: drop them again.");
                return;
            }
            std::vector<DroppedAudio> dropped;
            std::vector<std::pair<std::string, std::string>> failed;
            for (std::size_t i = 0; i < files.size(); ++i) {
                const auto at = static_cast<std::size_t>(
                    std::find(unique.begin(), unique.end(), files[i].first) - unique.begin());
                const bool again = std::find_if(files.begin(), files.begin() + static_cast<std::ptrdiff_t>(i),
                                                [&](const auto &f) { return f.first == files[i].first; }) !=
                                   files.begin() + static_cast<std::ptrdiff_t>(i);
                if (!captured[at].import) {
                    if (!again)
                        failed.emplace_back(files[i].second, captured[at].why);
                    continue; // SC-389: the others still come in
                }
                DroppedAudio file{files[i].second, *captured[at].import};
                if (again)
                    file.import.media = {}; // a file dropped twice is captured, and imported, once
                dropped.push_back(std::move(file));
            }
            (void)safe->landWhatRead(files, track, pos, separate, std::move(dropped), failed, appendMidi);
        });
        if (!started)
            return fail("The last drop is still being read.");
        capturing_ = true;
        return true;
    }
    if (!importAudio)
        return fail("Dropping audio needs an open project.");
    // Capture each path once. Uncommitted pool rows are shared by content across the batch.
    std::vector<DroppedAudio> dropped;
    std::vector<std::pair<std::string, std::string>> failed;
    std::unordered_map<std::string_view, std::optional<std::size_t>> captures;
    std::int64_t nextId = 0;
    for (const auto &[path, name] : files) {
        const auto [capture, first] = captures.try_emplace(path);
        DroppedAudio file{name, {}};
        if (first) {
            file.import.firstFreeId = nextId;
            std::string why;
            if (!importAudio(path, file.import, why)) {
                // SC-389: one bad file never stops the others; it is named when they have landed.
                failed.emplace_back(name, why.empty() ? std::string("it could not be read") : why);
                continue;
            }
            if (!file.import.media.opType.empty())
                nextId = std::max(nextId, file.import.mediaId + 1);
            capture->second = dropped.size();
        } else if (const auto previous = capture->second) {
            file.import = dropped[*previous].import;
            file.import.media = {};
        } else {
            continue; // A bad file dropped twice is named once.
        }
        dropped.push_back(std::move(file));
    }
    return landWhatRead(files, track, pos, separate, std::move(dropped), failed, appendMidi);
}
bool AdiRootComponent::landWhatRead(const std::vector<std::pair<std::string, std::string>> &files, std::int64_t track,
                                    std::int64_t pos, bool separate, std::vector<DroppedAudio> dropped,
                                    const std::vector<std::pair<std::string, std::string>> &failed, const AppendMidi &appendMidi) {
    // SC-389: what was read lands, one undo step; what was not is named, with why.
    const auto said = [&failed](std::size_t landed) {
        std::string line;
        if (failed.size() == 1)
            line = "\u201c" + failed[0].first + "\u201d could not be imported: " + failed[0].second;
        else {
            line = std::to_string(failed.size()) + " files could not be imported:";
            for (std::size_t i = 0; i < failed.size(); ++i)
                line += (i ? "; " : " ") + ("\u201c" + failed[i].first + "\u201d (" + failed[i].second + ")");
        }
        if (landed > 0)
            line += landed == 1 ? std::string(". The other file came in.")
                                : ". The other " + std::to_string(landed) + " came in.";
        return line;
    };
    if (dropped.empty()) {
        std::vector<OpRequest> batch;
        if (appendMidi && appendMidi(batch)) {
            if (!failed.empty()) say(said(1));
            return true;
        }
        return failed.empty() ? fail("Drop an audio file.") : fail(said(0));
    }
    const auto landed = dropped.size();
    if (!landPlainDrop(files, track, pos, separate, std::move(dropped), appendMidi))
        return false;
    if (!failed.empty())
        say(said(landed));
    return true;
}
bool AdiRootComponent::landPlainDrop(const std::vector<std::pair<std::string, std::string>> &files,
                                     std::int64_t track, std::int64_t pos, bool separate,
                                     std::vector<DroppedAudio> dropped, const AppendMidi &appendMidi) {
    (void)files;
    if (!view_.current())
        return fail("Dropping audio needs an open project.");
    // Distinct paths may carry the same bytes, including captures that were made
    // before any pool row existed. Repeated paths also reuse their captured ID.
    std::map<std::string, std::int64_t> pendingMedia;
    std::map<std::int64_t, std::int64_t> duplicateMedia;
    for (auto &file : dropped) {
        auto &captured = file.import;
        if (captured.media.opType != "media.import")
            continue;
        const auto &hash = captured.media.payload.at("row").at("hash_blake3").get_ref<const std::string &>();
        const auto [entry, inserted] = pendingMedia.try_emplace(hash, captured.mediaId);
        if (!inserted) {
            duplicateMedia.try_emplace(captured.mediaId, entry->second);
            captured.media = {};
        }
    }
    for (auto &file : dropped)
        if (const auto original = duplicateMedia.find(file.import.mediaId); original != duplicateMedia.end())
            file.import.mediaId = original->second;
    const auto forSong = recordingDefaultsFor(submitter_.store(), commands_.recordingDefaults());
    auto edit = adi::ui::dropAudio(*view_.current(), track, pos, std::move(dropped), separate,
                                   &forSong, &submitter_.store(), editRate());
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    // As with unreadable audio (SC-389), keep a good file if its companion failed.
    std::string midiWarning;
    const auto finishBatch = [&](auto &requests) {
        if (appendMidi && !appendMidi(requests))
            midiWarning = error_;
    };
    if (track != 0) {
        // SC-567: an empty MIDI track becomes an audio track in the drop's own batch.
        auto change = kindChangeFor(submitter_.store(), *view_.current(), track, false, edit.ops.front().label.c_str());
        if (!change)
            return fail("A MIDI track that holds anything takes no audio file.");
        edit.ops.insert(edit.ops.begin(), change->begin(), change->end());
        const edit_plan::Options options{editRate(), edit_plan::capturePolicy(commandSettings())};
        auto cleared = clip_edit::prepareAudioDropReplacement(submitter_.store(), track,
            {0, std::max<std::int64_t>(0, pos)}, {0, edit.endOnTarget}, options, edit.lastClip);
        if (!cleared.ok)
            return fail(std::move(cleared.error));
        if (!cleared.requests.empty()) {
            for (auto &request : cleared.requests)
                request.label = edit.ops.front().label;
            cleared.requests.insert(cleared.requests.end(), std::make_move_iterator(edit.ops.begin()),
                                    std::make_move_iterator(edit.ops.end()));
            finishBatch(cleared.requests);
            if (!commitEdit(std::move(cleared)))
                return false;
        } else {
            finishBatch(edit.ops);
            if (!submitEdits(std::move(edit.ops))) return false;
        }
    } else {
        finishBatch(edit.ops);
        if (!submitEdits(std::move(edit.ops))) return false;
    }
    if (!midiWarning.empty()) say(midiWarning);
    // The first clip selected, as a click on it selects it: its track, and its time.
    auto &sel = arrangement.geometry.selection;
    sel.track = edit.select;
    sel.toTrack = 0;
    sel.picked.clear();
    sel.clip = edit.clip;
    sel.pickedClips.clear();
    if (const auto now = view_.current())
        if (const auto *t = now->findTrack(edit.select))
            for (const auto &c : t->clips)
                if (c->id == edit.clip) {
                    sel.start = c->posTicks;
                    sel.end = c->posTicks + c->lengthTicks;
                }
    publishSelection();
    browser.focusInsertedClip();
    return true;
}
bool AdiRootComponent::groupTracks(bool ungroup, std::int64_t group) {
    // From the CURRENT cell, as every action is; the batch is one undo step, labelled as Live's
    // Edit menu names it.
    const auto current = view_.current();
    // Group Tracks takes every selected track (Shift+click on the headers, or a selection across
    // tracks); Ungroup the selected group.
    const auto id = group != 0 ? group : arrangement.geometry.selection.track;
    auto edit = ungroup ? ungroupTrack(current->tracks, id)
                        : ::adi::ui::groupTracks(current->tracks, arrangement.geometry.selectedTracks(reader()),
                                                 RowIds(submitter_.store().db()).next("tracks"));
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (ungroup) {
        settleRemoteMidi();
        std::string error;
        const std::array<std::int64_t, 1> removed{id};
        const bool ok = beforeUngroupTrack ? beforeUngroupTrack(id, error)
                                           : (!beforeDeleteTrack || beforeDeleteTrack(removed, error));
        if (!ok)
            return fail(std::move(error));
    }
    // A new group's own colour in the same step (ADR-0211 d2); ungrouping creates none.
    colourNewTrack(submitter_.store().db(), edit.ops, [this](std::int64_t t) { return arrangement.colourIndex(t); });
    if (!submitRoutingEdits(std::move(edit.ops)))
        return false;
    arrangement.geometry.selection.track = edit.select;
    arrangement.geometry.selection.toTrack = 0;
    arrangement.geometry.selection.picked.clear();
    arrangement.geometry.selection.clip = 0;
    arrangement.geometry.selection.pickedClips.clear();
    publishSelection();
    return true;
}
bool AdiRootComponent::returnHeardDuringSolo(const engine::TrackNode &track) const {
    const auto *snapshot = reader().get();
    if (!snapshot) return true;
    if (trackRenderDocument_) {
        if (const auto *strip = trackRenderDocument_->session().strips().stripFor(track.id))
            return strip->captureControls().audible;
    }
    return returnHeard(*snapshot, track);
}

bool AdiRootComponent::soloTrack(std::int64_t id, bool add) {
    // From the CURRENT cell (ADR-0201); the batch is one undo step.
    const auto current = view_.current();
    if (!current)
        return fail("Soloing needs an open project.");
    auto edit = soloTracks(current->tracks, id, arrangement.geometry.selectedTracks(reader()), commands_.exclusiveSolo(), add);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    return edit.ops.empty() || submitEdits(std::move(edit.ops));
}
void AdiRootComponent::selectClip(std::int64_t clip) {
    // As a click on it selects it: its track, and its time.
    const auto now = view_.current();
    if (!now)
        return;
    for (const auto &t : now->tracks)
        if (t)
            for (const auto &c : t->clips)
                if (c->id == clip) {
                    arrangement.releaseTakeSelection();
                    arrangement.takeHeaderTarget.reset();
                    auto &sel = arrangement.geometry.selection;
                    sel.track = t->id;
                    sel.toTrack = 0;
                    sel.picked.clear();
                    sel.clip = clip;
                    sel.pickedClips.clear();
                    sel.start = c->posTicks;
                    sel.end = c->posTicks + c->lengthTicks;
                    arrangement.locate(); // the stopped transport's readout, as a click moves it
                    publishSelection();
                    return;
                }
    for (const auto &t : now->tracks)
        if (t)
            for (const auto &c : t->takeClips)
                if (c && c->id == clip && c->laneId && *c->laneId != 0) {
                    auto &geo = arrangement.geometry;
                    auto &sel = geo.selection;
                    sel.track = t->id;
                    sel.toTrack = 0;
                    sel.picked.clear();
                    sel.clip = 0;
                    sel.pickedClips.clear();
                    sel.start = c->posTicks;
                    sel.end = c->posTicks + c->lengthTicks;
                    const bool supported = ArrangementView::supportsTakeLanes(t.get());
                    if (supported) {
                        geo.shownTakeLanes.insert(t->id);
                        if (geo.foldedTracks.erase(t->id) != 0) {
                            state_.foldedTracks = geo.foldedTracks;
                            deferPersist(false);
                        }
                    }
                    arrangement.takeHeaderTarget.reset();
                    const auto lanes = geo.takeLanes(*t);
                    const auto lane = std::ranges::find(lanes, *c->laneId, &engine::TakeLaneNode::id);
                    if (supported && lane != lanes.end() && !(state_.mixView && !state_.mixViewDetached)) {
                        arrangement.takeSelection = ArrangementView::TakeSelection{
                            t->id, *c->laneId, c->posTicks, c->posTicks + c->lengthTicks};
                        if (geo.lanesHeight > 0) {
                            const SnapshotReader next(now);
                            geo.reveal(next, t->id);
                            const int rowTop = geo.rowTop(next, t->id);
                            if (rowTop >= 0) {
                                const int laneCount = static_cast<int>(lane - lanes.begin()) + 1;
                                const int bottom = rowTop + geo.stackHeightFor(t->id) +
                                                   laneCount * ArrangementGeometry::takeLaneHeight;
                                geo.scrollY = std::min(geo.scrollY + std::max(0, bottom - geo.footTop(next)),
                                                       geo.maxScroll(next));
                            }
                        }
                    } else {
                        arrangement.takeSelection.reset();
                    }
                    arrangement.locate();
                    dirty_.mark(DirtySet::Layout | DirtySet::Status);
                    publishSelection();
                    return;
                }
}
void AdiRootComponent::selectLandedClips(std::span<const std::int64_t> clips) {
    if (clips.empty())
        return;
    if (const auto now = view_.current(); now && clips.size() > 1) {
        auto &geo = arrangement.geometry;
        const auto others = clips.subspan(1);
        bool revealed = false, unfolded = false;
        for (const auto &t : now->tracks) {
            if (!ArrangementView::supportsTakeLanes(t.get()))
                continue;
            if (!std::ranges::any_of(t->takeClips, [others](const auto &c) {
                    return c && c->laneId && *c->laneId != 0 && std::ranges::find(others, c->id) != others.end();
                }))
                continue;
            if (geo.shownTakeLanes.insert(t->id).second)
                revealed = true;
            if (geo.foldedTracks.erase(t->id) != 0)
                unfolded = true;
        }
        if (unfolded) {
            state_.foldedTracks = geo.foldedTracks;
            deferPersist(false);
        }
        if (revealed || unfolded)
            dirty_.mark(DirtySet::Layout | DirtySet::Status);
    }
    selectClip(clips.front());
}
TrackRecordState AdiRootComponent::recordState(std::int64_t track) const {
    return ::adi::ui::recordState(recordStates_, track);
}
bool AdiRootComponent::armTrack(std::int64_t id, bool add) {
    return toggleArm(id, add);
}
bool AdiRootComponent::toggleArm(std::optional<std::int64_t> clicked, bool add) {
    const auto current = view_.current();
    if (!current)
        return fail("Arming needs an open project.");
    const SnapshotReader snapshot(current);
    auto &selection = arrangement.geometry.selection;
    auto selected = arrangement.geometry.selectedTracks(snapshot);
    auto anchor = clicked.value_or(selection.track);
    if (!clicked) {
        const auto eligible = [&](std::int64_t id) {
            const auto *track = snapshot.findTrack(id);
            return track && armable(*track);
        };
        if (std::find(selected.begin(), selected.end(), anchor) == selected.end() || !eligible(anchor)) {
            const auto first = std::find_if(selected.begin(), selected.end(), eligible);
            if (first == selected.end())
                return false;
            anchor = *first;
        }
    }
    const auto states = freshRecordStates();
    auto edit = armTracks(current->tracks, states, anchor, selected, commands_.exclusiveArm(), add);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    const auto implicit = selectionArmedTrack_;
    const auto disarmsImplicit = [implicit](const OpRequest &request) {
        return request.payload.at("id") == implicit && request.payload.at("armed") == false;
    };
    if (implicit != 0 && std::any_of(edit.ops.begin(), edit.ops.end(), disarmsImplicit)) {
        if (!changeSelectionArming(0))
            return false;
        if (!::adi::ui::recordState(freshRecordStates(), implicit).armed)
            std::erase_if(edit.ops, disarmsImplicit);
    }
    if (!submitEdits(std::move(edit.ops)))
        return false;
    // An explicit Arm click also reveals its track without moving the insert marker.
    if (clicked && !::adi::ui::recordState(states, anchor).armed && selection.track != anchor) {
        if (const auto found = std::find(selected.begin(), selected.end(), anchor); found != selected.end())
            selected.erase(found);
        else
            selected.clear();
        selection.track = anchor;
        selection.toTrack = 0;
        selection.picked = std::move(selected);
        selection.clip = 0;
        selection.pickedClips.clear();
        selection.start = selection.end = selection.insert;
        arrangement.selectedLocator = 0;
        arrangement.selectedMeter = -1;
        arrangement.loopSelected = false;
        publishSelection();
    }
    return true;
}
bool AdiRootComponent::setMonitor(std::int64_t id, std::optional<Monitor> mode) {
    const auto current = view_.current();
    if (!current)
        return fail("Monitoring needs an open project.");
    auto edit = ::adi::ui::setMonitor(current->tracks, freshRecordStates(), id, arrangement.geometry.selectedTracks(reader()), mode);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    return edit.ops.empty() || submitEdits(std::move(edit.ops));
}
std::vector<const rows::Track *> AdiRootComponent::audioOutputSources(const rows::Model &model,
                                                                    std::int64_t clicked) const {
    const auto current = view_.current();
    if (!current)
        return {};
    const auto published = devices.publication ? devices.publication() : nullptr;
    const auto hasOutput = [&](const rows::Track &track) {
        const auto *node = current->findTrack(track.id);
        return node && track.kind != "master" && track.kind != "vca" && hasAudioMixer(*node, published.get());
    };
    const auto source = std::ranges::find(model.tracks, clicked, &rows::Track::id);
    if (source == model.tracks.end() || !hasOutput(*source))
        return {};
    std::vector<const rows::Track *> sources{&*source};
    const SnapshotReader snapshot(current);
    const auto selected = arrangement.geometry.selectedTracks(snapshot);
    if (std::ranges::find(selected, clicked) == selected.end())
        return sources;
    for (const auto &track : model.tracks)
        if (track.id != clicked && std::ranges::find(selected, track.id) != selected.end() && hasOutput(track))
            sources.push_back(&track);
    return sources;
}

std::vector<std::int64_t> AdiRootComponent::audioOutputChoices(std::int64_t id) const {
    const auto model = rows::readModel(submitter_.store());
    const auto sources = audioOutputSources(model, id);
    if (sources.empty())
        return {};
    const auto plan = engine::planGraph(model);
    if (!plan.indexOf(id))
        return {};
    // A destination feeding an eligible source would close a loop.
    const auto upstream = audioTrackLinks(plan, model, AudioRouteDirection::Upstream);
    std::vector<const rows::Track *> plannedTracks(plan.nodes.size());
    for (const auto &track : model.tracks)
        if (const auto node = plan.indexOf(track.id))
            plannedTracks[*node] = &track;
    std::vector<bool> wouldCycle(plan.nodes.size(), false);
    for (const auto *source : sources) {
        const auto start = plan.indexOf(source->id);
        if (!start)
            continue;
        const auto visited = reachableAudioTracks(upstream, *start);
        for (std::size_t node = 0; node < visited.size(); ++node)
            if (const auto *target = plannedTracks[node]; visited[node] && target && audioDestination(*source, *target))
                wouldCycle[node] = true;
    }
    std::vector<std::int64_t> choices;
    for (const auto &target : model.tracks) {
        const auto index = plan.indexOf(target.id);
        if (index && !wouldCycle[*index] && audioDestination(*sources.front(), target))
            choices.push_back(target.id);
    }
    std::ranges::sort(choices);
    return choices;
}

std::vector<std::int64_t> AdiRootComponent::trackAudioInputChoices(std::int64_t id) const {
    if (!hasTrackAudioInputStorage(submitter_.store()))
        return {};
    const auto model = rows::readModel(submitter_.store());
    const auto track = std::ranges::find(model.tracks, id, &rows::Track::id);
    if (track == model.tracks.end() || track->kind != "audio")
        return {};
    const auto plan = engine::planGraph(model);
    const auto receiver = plan.indexOf(id);
    if (!receiver)
        return {};
    // A source fed by the receiver would close a loop when it monitors that source.
    const auto downstream = reachableAudioTracks(audioTrackLinks(plan, model, AudioRouteDirection::Downstream), *receiver);
    std::vector<std::int64_t> choices;
    for (const auto &source : model.tracks)
        if (const auto index = plan.indexOf(source.id);
            index && !downstream[*index] && supportsTrackAudioInputSource(source.kind))
            choices.push_back(source.id);
    std::ranges::sort(choices);
    return choices;
}

bool AdiRootComponent::setTrackMidiOutput(std::int64_t id, std::optional<rows::MidiOutput> output,
                                          std::optional<rows::MidiTrackOutput> internal) {
    if (output && internal) return fail("Choose a single MIDI destination.");
    if (output) {
        const auto ports = midiTrackOutputs ? midiTrackOutputs() : std::vector<MidiPortListing>{};
        if (std::ranges::find(ports, output->port, &MidiPortListing::id) == ports.end())
            return fail("That MIDI output is unavailable. Enable its Track switch in Tempo & MIDI Settings.");
    }
    auto& store = submitter_.store();
    struct Prepared {
        std::vector<OpRequest> requests;
        CommitOptions options;
    } prepared;
    try {
        SQLite::Transaction read(store.db(), SQLite::TransactionBehavior::DEFERRED);
        prepared.options.expectHead.emplace(OpJournal(store).headSeq());
        const auto model = rows::readModel(store);
        const auto source = std::ranges::find(model.tracks, id, &rows::Track::id);
        if (source == model.tracks.end() || (source->kind != "midi" && source->kind != "instrument"))
            return fail("Choose a MIDI track to route.");
        for (const auto& route : model.routing) {
            if (!route.enabled || route.srcId != id || !route.midiOutput) continue;
            if (route.midiOutput == output && !source->midiTrackOutput) return true;
            prepared.requests.push_back(track_edits_detail::op("routing.disconnect", {{"id", route.id}}, "MIDI To"));
        }
        if (source->midiTrackOutput != internal) {
            Payload change{{"id", id}};
            if (internal) {
                change["destination"] = internal->destination;
                change["channel"] = internal->channel;
            }
            prepared.requests.push_back(track_edits_detail::op("routing.setMidiTrackOutput", std::move(change), "MIDI To"));
        }
        if (output) {
            RowIds ids(store.db());
            Payload payload{{"id", ids.next("routing")}, {"srcKind", "track"}, {"src", id},
                            {"dstKind", "hw_out"}, {"dst", 0}, {"kind", "main"},
                            {"midiPort", output->port}, {"midiChannel", output->channel}};
            if (output->mpeZone) {
                payload["mpeZone"] = output->mpeZone->upper ? "upper" : "lower";
                payload["mpeMembers"] = output->mpeZone->memberCount;
            }
            prepared.requests.push_back(track_edits_detail::op("routing.connect", std::move(payload), "MIDI To"));
        }
        read.commit();
    } catch (const std::exception& error) {
        return fail(error.what());
    }
    if (prepared.requests.empty()) return true;
    prepared.requests.front().selBefore = session_.advisory();
    return edited(submitter_.commitPrepared(std::move(prepared), [](Store& target, Prepared& edit, Actor) {
        return OpJournal(target).commit(edit.requests, edit.options);
    }));
}

bool AdiRootComponent::setTrackAudioOutput(std::int64_t id, std::int64_t destination) {
    struct Prepared {
        std::vector<OpRequest> requests;
        CommitOptions options;
    } prepared;
    auto &store = submitter_.store();
    try {
        const auto baseline = [&] {
            SQLite::Transaction read(store.db(), SQLite::TransactionBehavior::DEFERRED);
            prepared.options.expectHead.emplace(OpJournal(store).headSeq());
            const auto model = rows::readModel(store);
            const auto sources = audioOutputSources(model, id);
            const auto target = std::ranges::find(model.tracks, destination, &rows::Track::id);
            if (sources.empty() || target == model.tracks.end() || !audioDestination(*sources.front(), *target))
                throw std::runtime_error("That Audio To destination is unavailable.");
            RowIds ids(store.db());
            for (const auto *source : sources) {
                if (!audioDestination(*source, *target))
                    continue;
                const auto defaultDestination = defaultAudioDestination(model, *source);
                std::vector<const rows::Routing *> previous;
                for (const auto &route : model.routing)
                    if (route.enabled && route.kind == "main" && route.srcKind == "track" &&
                        route.srcId == source->id && route.dstKind == "track")
                        previous.push_back(&route);
                if (source->audioOutputMode != rows::TrackAudioOutputMode::Normal)
                    prepared.requests.push_back(track_edits_detail::op("routing.setTrackAudioOutputMode",
                        {{"id", source->id}, {"mode", "normal"}}, "Audio To"));
                const bool unchanged = previous.empty() ? destination == defaultDestination
                    : previous.size() == 1 && previous.front()->dstId == destination;
                if (unchanged)
                    continue;
                for (const auto *route : previous)
                    prepared.requests.push_back(track_edits_detail::op("routing.disconnect", {{"id", route->id}}, "Audio To"));
                if (destination != defaultDestination)
                    prepared.requests.push_back(track_edits_detail::op("routing.connect",
                        {{"id", ids.next("routing")}, {"srcKind", "track"}, {"src", source->id}, {"dstKind", "track"},
                         {"dst", destination}, {"kind", "main"}}, "Audio To"));
            }
            return engine::planGraph(model);
        }();
        if (prepared.requests.empty())
            return true;
        prepared.requests.front().selBefore = session_.advisory();
        prepared.options.beforeCommit = [&](SQLite::Database &, std::int64_t, std::string &error) {
            const auto candidate = rows::readModel(store);
            const auto plan = engine::planGraph(candidate);
            if (plan.cycle) {
                error = "That Audio To destination would create a routing loop.";
                return false;
            }
            for (const auto &problem : plan.problems)
                if (std::ranges::find(baseline.problems, problem) == baseline.problems.end()) {
                    error = problem;
                    return false;
                }
            return !validateAudioRouting || validateAudioRouting(candidate, error);
        };
        return edited(submitter_.commitPrepared(std::move(prepared), [](Store &target, Prepared &edit, Actor) {
            return OpJournal(target).commit(edit.requests, edit.options);
        }));
    } catch (const std::exception &e) {
        return fail(e.what());
    }
}

bool AdiRootComponent::setTrackAudioOutputMode(std::int64_t id, rows::TrackAudioOutputMode mode, std::string_view ref) {
    auto &store = editStore();
    try {
        const auto head = OpJournal(store).headSeq();
        const auto model = rows::readModel(store);
        const auto sources = audioOutputSources(model, id);
        std::vector<std::int64_t> ids;
        for (const auto *source : sources) ids.push_back(source->id);
        auto edit = prepareTrackAudioOutputMode(store, ids, mode, ref);
        if (!edit.ok) return fail(edit.error);
        if (edit.requests.empty()) return true;
        std::string error;
        if (validateAudioRouting && !validateAudioRouting(edit.candidate, error))
            return fail(error);
        struct Prepared {
            std::vector<OpRequest> requests;
            CommitOptions options;
        } prepared{std::move(edit.requests), {}};
        prepared.requests.front().selBefore = session_.advisory();
        prepared.options.expectHead = head;
        return edited(submitter_.commitPrepared(std::move(prepared), [](Store &target, Prepared &request, Actor) {
            return OpJournal(target).commit(request.requests, request.options);
        }));
    } catch (const std::exception &error) {
        return fail(error.what());
    }
}

bool AdiRootComponent::setTrackAudioInput(std::int64_t id, rows::TrackAudioInput route) {
    const auto current = view_.current();
    const auto *track = current ? current->findTrack(id) : nullptr;
    if (!track || track->kind != "audio")
        return fail("Audio inputs are available on audio tracks.");
    if (track->audioInput == route) return true;
    try {
        struct Prepared {
            std::vector<OpRequest> requests;
            CommitOptions options;
        } prepared{{adi::setTrackAudioInput(id, route)}, {}};
        prepared.requests.front().selBefore = session_.advisory();
        prepared.options.expectHead = OpJournal(editStore()).headSeq();
        prepared.options.beforeCommit = [&](SQLite::Database &, std::int64_t, std::string &error) {
            return !validateAudioRouting || validateAudioRouting(rows::readModel(editStore()), error);
        };
        return edited(submitter_.commitPrepared(std::move(prepared), [](Store &target, Prepared &request, Actor) {
            return OpJournal(target).commit(request.requests, request.options);
        }));
    } catch (const std::exception &error) {
        return fail(error.what());
    }
}

bool AdiRootComponent::setAudioInput(std::int64_t id, std::string_view ref) {
    const auto current = view_.current();
    const auto *track = current ? current->findTrack(id) : nullptr;
    if (!track || track->kind != "audio")
        return fail("Audio inputs are available on audio tracks.");
    const auto choices = audioInputs();
    if (ref != kResamplingInput &&
        std::none_of(choices.begin(), choices.end(), [&](const auto &choice) { return choice.ref == ref; }))
        return fail("That external input is unavailable. Open Audio Settings to configure inputs.");
    if (track->audioInput) {
        return submitEdits({adi::setTrackAudioInput(id, std::nullopt),
                            track_edits_detail::op("track.setInput", {{"id", id}, {"input", std::string(ref)}}, "Change \"Routing\"")});
    }
    if (track->inputRef && *track->inputRef == ref)
        return true;
    return submitEdit("track.setInput", {{"id", id}, {"input", std::string(ref)}}, "Change \"Routing\"");
}
bool AdiRootComponent::setMidiInput(std::int64_t id, std::string_view port, int channel) {
    const auto current = view_.current();
    const auto *track = current ? current->findTrack(id) : nullptr;
    if (!track || !isMidiTrack(*track) || channel < 0 || channel > 16)
        return fail("Choose a valid input on a MIDI track.");
    const auto previous = engine::midiInputChoice(track->inputRef ? std::string_view(*track->inputRef) : std::string_view{});
    if (previous.port == port && previous.channel == channel)
        return true;
    if (!port.empty() && port != previous.port && std::ranges::find(midiInputPorts, port, &MidiPortListing::id) == midiInputPorts.end())
        return fail("That MIDI input is unavailable. Check the port's Track switch in MIDI Settings.");
    return submitEdit("track.setInput", {{"id", id}, {"input", engine::midiInputRef({port, channel})}}, "MIDI From");
}
void AdiRootComponent::setRecordPending(bool pending) {
    if (recordPending_ == pending)
        return;
    recordPending_ = pending;
    mark(DirtySet::Transport);
}
void AdiRootComponent::setRecordingPermissionPending(bool pending) {
    if (recordingPermissionPending_ == pending)
        return;
    recordingPermissionPending_ = pending;
    mark(DirtySet::Transport);
}
bool AdiRootComponent::toggleRecord(bool alternate) {
    if (recordingPermissionPending_) {
        ++recordingStartIntent_;
        setRecordPending(false);
        setRecordingPermissionPending(false);
        return true;
    }
    if (recordPending_) {
        setRecordPending(false);
        return true;
    }
    if (!startRecording || !stopRecording || !recording)
        return fail("Recording runs in the application, with an audio device.");
    if (isRecording()) {
        stopRecording();
        mark(DirtySet::Transport);
        return true;
    }
    const bool rolling = mailbox_.desiredPlaying();
    if (mailbox_.playbackBlocked())
        return fail("Wait for the background render before recording.");
    if (!rolling && commands_.startPlaybackWithRecord() == alternate) {
        setRecordPending(true);
        return true;
    }
    return requestArrangementRecording(rolling ? timelineTick() : playStartTick(), rolling) ||
           recordingPermissionPending_;
}
std::int64_t AdiRootComponent::playStartTick() const {
    // A selected clip's start, a time selection's, or the insert marker; a song start set overrules them
    // (Live 12 manual 6.6: Set Song Start Time Here "overrules the default behavior, which triggers
    // playback at the insert marker or active time selection").
    const auto tick = arrangement.playStart();
    const auto current = view_.current();
    return current ? current->transport.songStartTicks.value_or(tick) : tick;
}
bool AdiRootComponent::prepareArrangementRecording(std::function<void(AdiRootComponent &)> retry) {
    if (!prepareRecordingInput)
        return true;
    const auto intent = ++recordingStartIntent_;
    const auto readiness = prepareRecordingInput(
        [window = juce::Component::SafePointer<AdiRootComponent>(this), intent, retry = std::move(retry)](bool granted) {
            auto *owner = window.getComponent();
            if (!owner || owner->recordingStartIntent_ != intent)
                return;
            owner->setRecordingPermissionPending(false);
            if (!granted) {
                owner->setRecordPending(false);
                owner->say("Microphone access was denied.");
            } else if (!owner->mailbox_.playbackBlocked() && !owner->isRecording()) {
                retry(*owner);
            }
        });
    setRecordingPermissionPending(readiness == RecordingInput::waiting);
    return readiness == RecordingInput::ready;
}
bool AdiRootComponent::requestArrangementRecording(std::int64_t takeStart, bool rolling) {
    if (!rolling && !mailbox_.hasRoom())
        return fail("Transport command queue is full");
    if (!prepareArrangementRecording([takeStart](AdiRootComponent &owner) {
            const bool playing = owner.mailbox_.desiredPlaying();
            (void)owner.requestArrangementRecording(playing ? owner.timelineTick() : takeStart, playing);
        }))
        return false;
    return beginArrangementRecording(takeStart, rolling);
}
bool AdiRootComponent::beginArrangementRecording(std::int64_t takeStart, bool rolling) {
    if (!startRecording || !stopRecording || !recording)
        return fail("Recording runs in the application, with an audio device.");
    if (!rolling && !mailbox_.hasRoom())
        return fail("Transport command queue is full");
    const auto insertTick = rolling && mailbox_.desiredPlaying() ? arrangement.geometry.selection.insert : takeStart;
    if (!startRecording(insertTick, rolling, midiOverdub()))
        return false;
    setRecordPending(false);
    if (const auto *current = reader().get()) {
        const auto armed = armedTracks(current->tracks, freshRecordStates());
        const auto clearUiAudition = [this](const std::vector<std::int64_t> &tracks) {
            for (const auto id : tracks)
                if (const auto active = arrangement.auditionedTakes.find(id);
                    active != arrangement.auditionedTakes.end())
                    arrangement.toggleTakeAudition(id, active->second);
        };
        clearUiAudition(armed.audio);
        clearUiAudition(armed.midi);
        // The armed audio tracks' lanes show the take as it grows.
        if (!capturingAudioTake || capturingAudioTake())
            arrangement.beginLiveTake(takeStart, armed.audio);
    }
    // A recording start plays the transport: the same op Play writes, so the history's transport state
    // agrees.
    if (!rolling) {
        OpRequest request;
        request.opType = "transport.play";
        request.payload = Payload::object();
        (void)submitter_.submit(std::move(request));
    }
    mark(DirtySet::Transport);
    return true;
}
ExportChoices AdiRootComponent::exportDefaults() const {
    // R36: without a time selection or an active loop, export covers the Arrangement.
    ExportChoices c;
    const auto &sel = arrangement.geometry.selection;
    const auto current = view_.current();
    if (sel.end != sel.start) {
        // A selection made right to left is the same range.
        c.startTicks = std::min(sel.start, sel.end);
        c.lengthTicks = std::max(sel.start, sel.end) - c.startTicks;
    } else if (current && current->transport.loopEnabled &&
               current->transport.loopEndTicks > current->transport.loopStartTicks) {
        c.startTicks = current->transport.loopStartTicks;
        c.lengthTicks = current->transport.loopEndTicks - current->transport.loopStartTicks;
    } else {
        c.startTicks = 0;
        const auto song = arrangementRange();
        c.lengthTicks = song.length;
        c.songEnd = song.songEnd;
    }
    if (current && current->sampleRate > 0)
        c.sampleRate = static_cast<int>(current->sampleRate);
    return c;
}
void AdiRootComponent::showInBrowser(const std::filesystem::path &file) {
    if (state_.panels.find(Panel::Browser)->collapsed && !toggle(Panel::Browser))
        return;
    browser.revealExported(file);
}
ExportRanges AdiRootComponent::exportRanges() const {
    ExportRanges ranges;
    const auto &sel = arrangement.geometry.selection;
    if (sel.end != sel.start)
        ranges.selection = ExportRange{std::min(sel.start, sel.end), std::abs(sel.end - sel.start)};
    if (const auto current = view_.current();
        current && current->transport.loopEndTicks > current->transport.loopStartTicks)
        ranges.loop = ExportRange{current->transport.loopStartTicks,
                                  current->transport.loopEndTicks - current->transport.loopStartTicks};
    ranges.song = arrangementRange();
    return ranges;
}
void AdiRootComponent::setAutomationMode(bool on) {
    automationMode_ = on;
    if (!on) {
        arrangement.canvas.clearAutomationSelection();
        arrangement.canvas.resetAutomationValueInput();
    }
    refreshAdditionalAutomationLanes();
    namesBar.automation.setToggleState(on, juce::dontSendNotification);
    say(on ? "Choose an automation device and parameter on the track header, or click the control itself. "
             "Click the line to add a breakpoint. Click a breakpoint to delete it, or drag it to move it."
           : "");
    arrangement.repaint();
}
std::vector<AutomationTarget> AdiRootComponent::automationChoices(std::int64_t track) const {
    const auto current = view_.current();
    if (!current)
        return {};
    const auto published = automationParameters ? automationParameters(track)
                                                : devices.publication ? devices.publication() : nullptr;
    auto choices = ::adi::ui::automationChoices(*current, track, published.get(), 0, grooves.available);
    // The chooser lists the track's own devices. One inside a rack joins them while its lane is the one shown.
    if (const auto shown = state_.automationChoices.find(track);
        published && shown != state_.automationChoices.end() && shown->second.ownerKind == "device" &&
        std::ranges::find(*published, shown->second.ownerId, &DevicePanelData::id) == published->end())
        if (const auto *device = publishedDevice(*published, shown->second.ownerId); device && device->track == track)
            appendDeviceTargets(*device, choices);
    return choices;
}
std::vector<AutomationTarget> AdiRootComponent::deviceAutomationChoices(std::int64_t track, std::int64_t id) const {
    const auto published = automationParameters ? automationParameters(track)
                                                : devices.publication ? devices.publication() : nullptr;
    std::vector<AutomationTarget> choices;
    if (published)
        if (const auto *device = publishedDevice(*published, id); device && device->track == track)
            appendDeviceTargets(*device, choices);
    return choices;
}
AutomationTarget AdiRootComponent::automationTarget(std::int64_t track) const {
    const auto selection = state_.automationChoices.find(track);
    if (selection == state_.automationChoices.end())
        return volumeTarget(track);
    const auto current = view_.current();
    const auto *node = current ? current->findTrack(track) : nullptr;
    if (!node)
        return volumeTarget(track);
    const auto &chosen = selection->second;
    const auto matches = [&](const AutomationTarget &target) {
        return target.ownerKind == chosen.ownerKind && target.ownerId == chosen.ownerId &&
               target.paramRef == chosen.paramRef;
    };
    if (chosen.ownerKind == "track" && chosen.ownerId == track) {
        if (grooves.available && chosen.paramRef == "grooveAmount" && node->kind == "master")
            return grooveAmountTarget(track);
        if (chosen.paramRef == "songTempo" && node->kind == "master")
            return songTempoTarget(track);
        if (chosen.paramRef == "pan")
            return panTarget(track);
        if (chosen.paramRef == "mute" && node->kind != "master")
            return activatorTarget(track);
    }
    if (chosen.ownerKind == "routing") {
        for (const auto &target : ::adi::ui::automationChoices(*current, track, nullptr))
            if (matches(target))
                return target;
    }
    if (chosen.ownerKind == "device")
        if (const auto published = devices.publication ? devices.publication() : nullptr)
            if (const auto *found = publishedDevice(*published, chosen.ownerId); found && found->track == track) {
                const auto &device = *found;
                if (chosen.paramRef == kDeviceActivatorParamRef) {
                    auto target = deviceActivatorTarget(device);
                    if (device.activatorAvailable || envelopeOf(*current, target).lane)
                        return target;
                    return volumeTarget(track);
                }
                const auto cached = automationTargets_.find(track);
                if (device.metadata || !device.declarations().empty()) {
                    for (const auto &parameter : device.declarations()) {
                        if (cached != automationTargets_.end() && matches(cached->second) &&
                            !cached->second.nativeParamId.empty() && parameter.id != cached->second.nativeParamId)
                            continue;
                        if (auto target = deviceTarget(device, parameter); target && matches(*target))
                            return std::move(*target);
                    }
                    return volumeTarget(track);
                }
                if (cached != automationTargets_.end() && matches(cached->second)) {
                    auto target = cached->second;
                    target.device = device.name;
                    return target;
                }
                // A reopened project has the address but has yet to resolve the hidden device's
                // descriptor. Keep the result for subsequent frames without a new catalog read.
                for (auto &target : automationChoices(track))
                    if (matches(target)) {
                        automationTargets_.insert_or_assign(track, target);
                        return std::move(target);
                    }
            }
    return volumeTarget(track);
}
void AdiRootComponent::showAutomation(std::int64_t track, const AutomationTarget &target) {
    const auto current = view_.current();
    if (!current || !current->findTrack(track))
        return;
    auto selected = target;
    if (target.ownerKind == "routing") {
        const auto mixerChoices = ::adi::ui::automationChoices(*current, track, nullptr);
        const auto found = std::find(mixerChoices.begin(), mixerChoices.end(), target);
        if (found == mixerChoices.end())
            return;
        selected = *found;
    }
    if (selected.ownerKind == "device")
        automationTargets_.insert_or_assign(track, selected);
    else
        automationTargets_.erase(track);
    if (!automationMode_)
        setAutomationMode(true);

    bool changed = state_.hiddenAutomationOverlays.erase(track) != 0;
    auto &saved = state_.automationChoices;
    if (selected == volumeTarget(track))
        changed = saved.erase(track) != 0 || changed;
    else {
        const WindowState::AutomationChoice choice{selected.ownerKind, selected.ownerId, selected.paramRef};
        const auto before = saved.find(track);
        if (before == saved.end() || before->second != choice) {
            saved.insert_or_assign(track, choice);
            changed = true;
        }
    }
    if (changed) {
        arrangement.canvas.resetAutomationValueInput();
        if (!persist()) {
            say("Automation choice could not be saved. " + error_);
            arrangement.repaint();
            return;
        }
    }
    say("Automation Mode shows " + (selected.ownerKind == "device" ? selected.device + ": " : std::string()) +
        selected.paramName + ".");
    arrangement.repaint();
}
void AdiRootComponent::followAutomation(std::int64_t track, const AutomationTarget &target) {
    if (automationMode_ && (state_.hiddenAutomationOverlays.contains(track) || automationTarget(track) != target))
        showAutomation(track, target);
}
void AdiRootComponent::followDeviceAutomation(std::int64_t device, const std::string &parameter) {
    if (automationMode_)
        if (const auto target = deviceAutomationTarget(device, parameter))
            followAutomation(target->first, target->second);
}
namespace {
bool sameAutomationLaneStructure(const engine::Snapshot *a, const engine::Snapshot *b) {
    if (a == b)
        return true;
    if (!a || !b)
        return false;
    // A track's name names the lanes of the sends to it (SC-547).
    const auto sameTrack = [](const auto &left, const auto &right) {
        return left == right || (left && right && left->id == right->id && left->name == right->name);
    };
    const auto sameSend = [](const auto &left, const auto &right) {
        return left == right || (left && right && left->id == right->id && left->sourceKind == right->sourceKind &&
                                 left->sourceId == right->sourceId);
    };
    const auto sameLane = [](const auto &left, const auto &right) {
        return left == right || (left && right && left->id == right->id && left->ownerKind == right->ownerKind &&
            left->ownerId == right->ownerId && left->paramRef == right->paramRef && left->paramName == right->paramName &&
            left->visible == right->visible && left->height == right->height && left->valueDomain == right->valueDomain &&
            left->unit == right->unit && left->minValue == right->minValue && left->maxValue == right->maxValue &&
            left->defaultValue == right->defaultValue);
    };
    return std::equal(a->tracks.begin(), a->tracks.end(), b->tracks.begin(), b->tracks.end(), sameTrack) &&
           std::equal(a->sends.begin(), a->sends.end(), b->sends.begin(), b->sends.end(), sameSend) &&
           std::equal(a->automationLanes.begin(), a->automationLanes.end(), b->automationLanes.begin(),
                      b->automationLanes.end(), sameLane);
}

bool sameAutomationLaneOwners(const ParameterPublication *a, const ParameterPublication *b) {
    if (a == b)
        return true;
    return a && b && std::equal(a->begin(), a->end(), b->begin(), b->end(), [](const auto &left, const auto &right) {
        return left.id == right.id && left.track == right.track && left.instance == right.instance &&
               left.name == right.name && left.available == right.available && left.metadata == right.metadata &&
               std::equal(left.rackChains.begin(), left.rackChains.end(), right.rackChains.begin(), right.rackChains.end(),
                          [](const auto &one, const auto &other) {
                              return sameAutomationLaneOwners(&one.devices, &other.devices);
                          });
    });
}

using AutomationCatalog = std::function<const ParameterPublication *(std::int64_t)>;
std::optional<std::pair<std::int64_t, AutomationTarget>> additionalLaneTarget(
    const engine::Snapshot &snapshot, const ParameterPublication *devices, const engine::AutomationLaneNode &lane,
    bool groovePool, const AutomationCatalog &catalogForTrack = {}) {
    auto track = lane.ownerId;
    AutomationTarget target;
    if (lane.ownerKind == "track") {
        if (lane.paramRef == "volume")
            return std::pair{track, volumeTarget(track)};
        if (lane.paramRef == "pan")
            return std::pair{track, panTarget(track)};
        if (lane.paramRef == "mute")
            return std::pair{track, activatorTarget(track)};
        if (groovePool && lane.paramRef == "grooveAmount")
            if (const auto *node = snapshot.findTrack(track); node && node->kind == "master")
                return std::pair{track, grooveAmountTarget(track)};
    } else if (lane.ownerKind == "routing") {
        const auto send = std::find_if(snapshot.sends.begin(), snapshot.sends.end(), [&](const auto &entry) {
            return entry && entry->id == lane.ownerId && entry->sourceKind == "track";
        });
        if (send == snapshot.sends.end())
            return std::nullopt;
        track = (*send)->sourceId;
        // A send's lane is named by its return as it is now, as the chooser names it (SC-547).
        if (lane.paramRef == "gain_db") {
            for (auto &choice : ::adi::ui::automationChoices(snapshot, track, nullptr))
                if (choice.ownerKind == "routing" && choice.ownerId == lane.ownerId)
                    return std::pair{track, std::move(choice)};
            return std::pair{track, sendTarget(lane.ownerId, lane.paramName.empty() ? "Send" : lane.paramName)};
        }
    } else if (lane.ownerKind == "device" && devices) {
        const auto *dev = publishedDevice(*devices, lane.ownerId);
        if (!dev)
            return std::nullopt;
        track = dev->track;
        if (lane.paramRef == kDeviceActivatorParamRef)
            return std::pair{track, deviceActivatorTarget(*dev)};
        const auto findParameter = [&](const DevicePanelData &description) -> std::optional<AutomationTarget> {
            for (const auto &parameter : description.declarations())
                if (auto candidate = deviceTarget(description, parameter); candidate &&
                    candidate->valueDomain == lane.valueDomain &&
                    automation_override_detail::sameParam(lane.ownerKind, lane.paramRef, candidate->paramRef))
                    return candidate;
            return std::nullopt;
        };
        if (auto candidate = findParameter(*dev))
            return std::pair{track, std::move(*candidate)};
        if (dev->available && !dev->metadata && dev->declarations().empty() && catalogForTrack)
            if (const auto *catalog = catalogForTrack(track))
                if (const auto *description = publishedDevice(*catalog, dev->id); description && description->track == track)
                    if (auto candidate = findParameter(*description))
                        return std::pair{track, std::move(*candidate)};
        target.device = dev->name;
    } else
        return std::nullopt;
    target.ownerKind = lane.ownerKind;
    target.ownerId = lane.ownerId;
    target.paramRef = lane.paramRef;
    if (lane.ownerKind == "device") {
        std::uint32_t parameter = 0;
        if (parseDeviceParamRef(lane.paramRef, parameter))
            target.paramRef = std::to_string(parameter);
    }
    target.paramName = lane.paramName.empty() ? lane.paramRef : lane.paramName;
    target.valueDomain = lane.valueDomain;
    target.stepped = lane.valueDomain == "enum";
    target.unit = lane.unit;
    target.defaultValue = lane.defaultValue;
    target.minimum = lane.minValue.value_or(0.);
    target.maximum = lane.maxValue.value_or(1.);
    if (target.maximum <= target.minimum) {
        target.minimum = 0.;
        target.maximum = 1.;
    }
    target.footIsSilence = false;
    return std::pair{track, std::move(target)};
}
} // namespace

void AdiRootComponent::refreshAdditionalAutomationLanes() {
    const auto snapshot = automationMode_ ? view_.current() : nullptr;
    const auto published = snapshot && devices.publication ? devices.publication() : nullptr;
    if (sameAutomationLaneStructure(automationLaneSnapshot_.get(), snapshot.get()) &&
        sameAutomationLaneOwners(automationLanePublication_.get(), published.get())) {
        automationLaneSnapshot_ = snapshot;
        automationLanePublication_ = published;
        return;
    }
    automationLaneSnapshot_ = snapshot;
    automationLanePublication_ = published;
    additionalAutomationLanes_.clear();
    std::map<std::int64_t, std::shared_ptr<const ParameterPublication>> catalogs;
    const AutomationCatalog catalogForTrack = [&](std::int64_t track) -> const ParameterPublication * {
        if (!automationParameters)
            return nullptr;
        const auto [entry, inserted] = catalogs.try_emplace(track);
        if (inserted)
            entry->second = automationParameters(track);
        return entry->second.get();
    };
    if (snapshot)
        for (const auto &lane : snapshot->automationLanes) {
            if (!lane || !lane->visible)
                continue;
            auto entry = additionalLaneTarget(*snapshot, published.get(), *lane, grooves.available, catalogForTrack);
            if (!entry || !snapshot->findTrack(entry->first))
                continue;
            auto &trackLanes = additionalAutomationLanes_[entry->first];
            if (std::any_of(trackLanes.begin(), trackLanes.end(), [&](const auto &existing) {
                    return existing.target == entry->second;
                }))
                continue;
            const auto height = lane->height == 0 ? 42 : static_cast<int>(std::clamp<std::int64_t>(lane->height, 24, 512));
            const auto resized = laneViewHeights_.find(lane->id);
            trackLanes.push_back({std::move(entry->second), resized == laneViewHeights_.end() ? height : resized->second});
        }
    layoutAdditionalAutomationLanes();
}

void AdiRootComponent::layoutAdditionalAutomationLanes() {
    decltype(arrangement.geometry.automationLaneHeights) heights;
    for (const auto &[track, lanes] : additionalAutomationLanes_)
        if (automationLanesExpanded(track)) {
            int height = 0;
            for (const auto &lane : lanes) {
                if (height > std::numeric_limits<int>::max() - ArrangementGeometry::kMaxTrackHeight - lane.height)
                    break;
                height += lane.height;
            }
            heights.emplace(track, height);
        }
    if (arrangement.geometry.automationLaneHeights != heights)
        arrangement.geometry.automationLaneHeights = std::move(heights);
    dirty_.mark(DirtySet::All);
}

const std::vector<AdditionalAutomationLane> &AdiRootComponent::additionalAutomationLanes(std::int64_t track) const {
    static const std::vector<AdditionalAutomationLane> empty;
    const auto found = additionalAutomationLanes_.find(track);
    return found == additionalAutomationLanes_.end() ? empty : found->second;
}

bool AdiRootComponent::automationLanesExpanded(std::int64_t track) const {
    return automationMode_ && !state_.collapsedAutomationLanes.contains(track);
}

bool AdiRootComponent::automationOverlayShown(std::int64_t track) const {
    if (!automationMode_ || state_.hiddenAutomationOverlays.contains(track))
        return false;
    const auto &lanes = additionalAutomationLanes(track);
    if (lanes.empty() || !automationLanesExpanded(track) || arrangement.geometry.foldedTracks.contains(track))
        return true;
    const auto selected = automationTarget(track);
    return std::none_of(lanes.begin(), lanes.end(), [&](const auto &lane) { return lane.target == selected; });
}

bool AdiRootComponent::automationTargetShown(std::int64_t track, const AutomationTarget &target) const {
    if (!automationMode_ || !arrangement.geometry.shown(track) || arrangement.geometry.foldedTracks.contains(track))
        return false;
    if (automationOverlayShown(track) && target == automationTarget(track))
        return true;
    const auto &lanes = additionalAutomationLanes(track);
    return automationLanesExpanded(track) &&
           std::any_of(lanes.begin(), lanes.end(), [&](const auto &lane) { return lane.target == target; });
}

bool AdiRootComponent::addAutomationLane(std::int64_t track, const AutomationTarget &target) {
    const auto snapshot = view_.current();
    if (!snapshot || !snapshot->findTrack(track))
        return fail("That track is gone.");
    auto chosen = automationTarget(track);
    if (chosen != target || target.ownerKind == "routing") {
        const auto choices = target.ownerKind == "routing"
            ? ::adi::ui::automationChoices(*snapshot, track, nullptr, target.ownerId)
            : target.ownerKind == "device" ? deviceAutomationChoices(track, target.ownerId)
            : automationChoices(track);
        const auto found = std::find(choices.begin(), choices.end(), target);
        if (found == choices.end())
            return fail("That control is no longer available.");
        chosen = *found;
    }
    if (isSongTempo(chosen))
        return false;
    const auto envelope = envelopeOf(*snapshot, chosen);
    if (!envelope.lane || !envelope.lane->visible) {
        OpRequest request;
        if (envelope.lane)
            request = automation::setLaneVisible(envelope.lane->id, true);
        else {
            RowIds rows(submitter_.store().db());
            auto lane = automationLaneSpec(chosen, automationCurrent(chosen), rows.next("automation_lanes"), true);
            lane.visible = true;
            request = automation::createLane(lane);
        }
        request.label = "Add Automation Lane";
        if (!submitEdits({std::move(request)}))
            return false;
    }
    if (!automationMode_)
        setAutomationMode(true);
    const bool wasCollapsed = state_.collapsedAutomationLanes.erase(track) != 0;
    arrangement.canvas.clearAutomationSelection();
    arrangement.canvas.resetAutomationValueInput();
    refreshAdditionalAutomationLanes();
    if (wasCollapsed) {
        layoutAdditionalAutomationLanes();
        if (!persist())
            say("Automation lane view could not be saved. " + error_);
    }
    return true;
}

void AdiRootComponent::resizeAutomationLane(std::int64_t track, const AutomationTarget &target, int height) {
    const auto snapshot = current();
    const auto found = additionalAutomationLanes_.find(track);
    if (!snapshot || found == additionalAutomationLanes_.end())
        return;
    const auto *lane = envelopeOf(*snapshot, target).lane;
    if (!lane || !lane->visible)
        return;
    for (auto &entry : found->second)
        if (entry.target == target) {
            entry.height = std::clamp(height, 24, 512);
            laneViewHeights_[lane->id] = entry.height;
            layoutAdditionalAutomationLanes();
            return;
        }
}

bool AdiRootComponent::addAutomatedLanes(std::int64_t track, bool includeSelection) {
    const auto snapshot = view_.current();
    if (!snapshot || !snapshot->findTrack(track))
        return fail("That track is gone.");
    const auto published = devices.publication ? devices.publication() : nullptr;
    std::vector<OpRequest> requests;
    const auto selected = automationTarget(track);
    const auto *promoted = includeSelection ? envelopeOf(*snapshot, selected).lane : nullptr;
    if (includeSelection && !isSongTempo(selected) && (!promoted || !promoted->visible)) {
        if (promoted) {
            requests.push_back(automation::setLaneVisible(promoted->id, true));
        } else {
            RowIds rows(submitter_.store().db());
            auto spec = automationLaneSpec(selected, automationCurrent(selected), rows.next("automation_lanes"), true);
            spec.visible = true;
            requests.push_back(automation::createLane(spec));
        }
        requests.back().label = "Add Automated Lanes";
    }
    for (const auto &lane : snapshot->automationLanes) {
        if (!lane || lane.get() == promoted || lane->visible || std::none_of(lane->envelopes.begin(), lane->envelopes.end(), [](const auto &data) {
                return data && !data->clipId && !data->points.empty();
            }))
            continue;
        const auto target = additionalLaneTarget(*snapshot, published.get(), *lane, grooves.available);
        if (target && target->first == track && envelopeOf(*snapshot, target->second).lane == lane.get()) {
            auto request = automation::setLaneVisible(lane->id, true);
            request.label = "Add Automated Lanes";
            requests.push_back(std::move(request));
        }
    }
    if (!submitEdits(std::move(requests)))
        return false;
    if (!automationMode_)
        setAutomationMode(true);
    const bool wasCollapsed = state_.collapsedAutomationLanes.erase(track) != 0;
    arrangement.canvas.clearAutomationSelection();
    arrangement.canvas.resetAutomationValueInput();
    refreshAdditionalAutomationLanes();
    if (wasCollapsed) {
        layoutAdditionalAutomationLanes();
        if (!persist())
            say("Automation lane view could not be saved. " + error_);
    }
    return true;
}

bool AdiRootComponent::removeAutomationLane(std::int64_t track, const AutomationTarget &target, bool following) {
    const auto snapshot = view_.current();
    const auto &lanes = additionalAutomationLanes(track);
    auto entry = std::find_if(lanes.begin(), lanes.end(), [&](const auto &lane) { return lane.target == target; });
    if (!snapshot || entry == lanes.end())
        return fail("That automation lane is no longer visible.");
    std::vector<OpRequest> requests;
    for (; entry != lanes.end(); ++entry) {
        const auto *lane = envelopeOf(*snapshot, entry->target).lane;
        if (!lane || !lane->visible)
            return fail("That automation lane is no longer visible.");
        requests.push_back(automation::setLaneVisible(lane->id, false));
        requests.back().label = "Remove Automation Lane";
        if (!following)
            break;
    }
    if (!submitEdits(std::move(requests)))
        return false;
    arrangement.canvas.clearAutomationSelection();
    arrangement.canvas.resetAutomationValueInput();
    refreshAdditionalAutomationLanes();
    return true;
}

void AdiRootComponent::toggleAutomationLanes(std::int64_t track) {
    const auto &lanes = additionalAutomationLanes(track);
    if (lanes.empty())
        return;
    const bool collapsing = state_.collapsedAutomationLanes.erase(track) == 0;
    if (collapsing)
        state_.collapsedAutomationLanes.insert(track);
    arrangement.canvas.clearAutomationSelection();
    arrangement.canvas.resetAutomationValueInput();
    layoutAdditionalAutomationLanes();
    if (collapsing && state_.hiddenAutomationOverlays.contains(track)) {
        showAutomation(track, lanes.front().target);
        if (!state_.hiddenAutomationOverlays.contains(track))
            return;
    }
    if (!persist())
        say("Automation lane view could not be saved. " + error_);
}

void AdiRootComponent::hideAutomationOverlay(std::int64_t track) {
    if (!state_.hiddenAutomationOverlays.insert(track).second)
        return;
    arrangement.canvas.clearAutomationSelection();
    arrangement.canvas.resetAutomationValueInput();
    if (!persist())
        say("Automation lane view could not be saved. " + error_);
    arrangement.repaint();
}

std::optional<std::pair<std::int64_t, AutomationTarget>> AdiRootComponent::deviceAutomationTarget(
    std::int64_t device, const std::string &parameter) const {
    const auto published = devices.publication ? devices.publication() : nullptr;
    const auto current = view_.current();
    if (!published || !current)
        return std::nullopt;
    const auto find = [&](const DevicePanelData &data) -> std::optional<std::pair<std::int64_t, AutomationTarget>> {
        for (const auto &entry : data.declarations())
            if (entry.id == parameter) {
                if (auto target = deviceTarget(data, entry))
                    return std::pair{data.track, std::move(*target)};
                break;
            }
        return std::nullopt;
    };
    const auto *entry = publishedDevice(*published, device);
    if (!entry || !current->findTrack(entry->track))
        return std::nullopt;
    if (parameter == kDeviceActivatorParamRef)
        return entry->activatorAvailable ? std::optional{std::pair{entry->track, deviceActivatorTarget(*entry)}}
                                         : std::nullopt;
    if (entry->metadata || !entry->declarations().empty() || !automationParameters)
        return find(*entry);
    if (const auto declarations = automationParameters(entry->track))
        if (const auto *meta = publishedDevice(*declarations, device))
            return find(*meta);
    return std::nullopt;
}
bool AdiRootComponent::showDeviceAutomation(std::int64_t device, const std::string &parameter) {
    const auto found = deviceAutomationTarget(device, parameter);
    if (!found)
        return fail("That parameter cannot be automated.");
    showAutomation(found->first, found->second);
    return true;
}
double AdiRootComponent::automationCurrent(const AutomationTarget &target) const {
    const auto current = view_.current();
    if (!current)
        return target.minimum;
    if (target.ownerKind == "track") {
        const auto *t = current->findTrack(target.ownerId);
        if (!t)
            return target.minimum;
        if (isSongTempo(target))
            return current->tempo ? current->tempo->bpmAt(0) : target.defaultValue;
        if (target.paramRef == "grooveAmount")
            return grooves.pool().amount;
        if (target.paramRef == "mute")
            return t->muted ? 1.0 : 0.0;
        return target.paramRef == "pan" ? t->pan : t->volumeDb;
    }
    if (target.ownerKind == "routing") {
        for (const auto &s : current->sends)
            if (s && s->id == target.ownerId)
                return s->gainDb;
        return target.minimum;
    }
    // A visible control can supply its current value. Other choices keep
    // their declared default from the metadata that built the chooser.
    if (const auto published = devices.publication ? devices.publication() : nullptr)
        if (const auto *d = publishedDevice(*published, target.ownerId)) {
            if (target.paramRef == kDeviceActivatorParamRef)
                return d->enabled ? 1.0 : 0.0;
            for (const auto &r : d->parameters())
                if (r.id == target.nativeParamId)
                    return r.playing;
        }
    return target.defaultValue;
}
double AdiRootComponent::automationPlaying(const AutomationTarget &target) const {
    const auto current = view_.current();
    if (!current)
        return target.minimum;
    if (target.ownerKind == "track" || target.ownerKind == "routing") {
        if (isSongTempo(target))
            return current->tempo ? current->tempo->bpmAt(timelineTick()) : target.defaultValue;
        if (const auto played = followedLane(*current, target.ownerKind, target.ownerId, target.paramRef, timelineTick());
            played.value)
            return *played.value;
    } else if (target.paramRef == kDeviceActivatorParamRef) {
        if (const auto published = devices.publication ? devices.publication() : nullptr)
            if (const auto *d = publishedDevice(*published, target.ownerId)) {
                if (!d->playingEnabled.has_value()) {
                    const auto played = followedLane(*current, target.ownerKind, target.ownerId, target.paramRef, timelineTick());
                    if (played.value)
                        return *played.value;
                }
                return d->enabledNow() ? 1.0 : 0.0;
            }
    }
    return automationCurrent(target);
}
// SC-547: Main displays the tempo map. Replace only touched rows and keep the row id on a move.
// The projected point with id zero, if present, is the engine's implicit start, never a row to remove.
bool AdiRootComponent::editSongTempo(std::vector<engine::AutomationPointNode> points,
                                     std::vector<std::uint64_t> remove, const char *label) {
    const auto current = view_.current();
    if (!current || !current->songTempo || !current->tempo)
        return false;
    const auto &before = current->songTempo->envelopes.front()->points;
    auto &store = submitter_.store();
    CommitOptions options;
    std::vector<OpRequest> ops;
    try {
        options.expectHead.emplace(History(store).head());
        std::set<std::uint64_t> erase(remove.begin(), remove.end());
        erase.erase(0); // The implicit start has no row to remove.
        std::set<std::int64_t> ticks;
        for (const auto &point : points) {
            if (point.time < 0 || !ticks.insert(point.time).second || !std::isfinite(point.value) ||
                point.value < kMinTempo || point.value > kMaxTempo)
                return fail("Song Tempo needs one value from 20 to 999 BPM per tick.");
            if (point.id)
                erase.insert(point.id);
        }
        SQLite::Statement rows(store.db(), "SELECT id,pos_ticks,bpm,curve,tension FROM tempo_map ORDER BY pos_ticks");
        for (const auto &old : before) {
            if (!old.id)
                continue;
            const auto event = std::lower_bound(current->tempo->events.begin(), current->tempo->events.end(), old.time,
                [](const auto &entry, auto tick) { return entry.posTicks < tick; });
            if (event == current->tempo->events.end() || !rows.executeStep() ||
                static_cast<std::uint64_t>(rows.getColumn(0).getInt64()) != old.id ||
                rows.getColumn(1).getInt64() != old.time || rows.getColumn(2).getDouble() != old.value ||
                rows.getColumn(3).getInt() != event->curve || rows.getColumn(4).getDouble() != event->tension)
                return fail("Song Tempo changed during the edit.");
            if (erase.erase(old.id) || ticks.contains(old.time))
                ops.push_back(track_edits_detail::op("project.removeTempoEvent", {{"pos", old.time}}, label));
        }
        if (!erase.empty() || rows.executeStep())
            return fail("Song Tempo changed during the edit.");
        RowIds ids(store.db());
        for (const auto &point : points) {
            const bool bend = point.curve == static_cast<std::uint8_t>(engine::CurveShape::Bezier);
            if (point.curve > 1 && !bend)
                return fail("Song Tempo supports steps, straight ramps and bends.");
            const auto id = point.id ? static_cast<std::int64_t>(point.id) : ids.next("tempo_map");
            ops.push_back(track_edits_detail::op("project.insertTempoEvent",
                {{"id", id}, {"pos", point.time}, {"bpm", point.value}, {"curve", bend ? 2 : point.curve},
                 {"tension", bend ? point.tension : 0.f}}, label));
        }
    } catch (const std::exception &error) {
        return fail(error.what());
    }
    if (ops.empty())
        return false;
    ops.front().selBefore = session_.advisory();
    return edited(submitter_.commitPrepared(ops, [&](Store &target, Actor) {
        return OpJournal(target).commit(ops, options);
    }));
}

bool AdiRootComponent::addAutomationPoint(std::int64_t track, std::int64_t tick, double value, bool exactValue) {
    return addAutomationPoint(track, automationTarget(track), tick, value, exactValue);
}
bool AdiRootComponent::addAutomationPoint(std::int64_t track, const AutomationTarget &target, std::int64_t tick,
                                          double value, bool exactValue) {
    const auto current = view_.current();
    if (current == nullptr || current->findTrack(track) == nullptr)
        return fail("That track is gone.");
    if (automationMode_ && !automationTargetShown(track, target))
        return fail("That automation lane is no longer visible.");
    const auto envelope = envelopeOf(*current, target);
    if (exactValue) {
        if (!editableEnvelope(envelope))
            return fail("Adding a value requires an envelope in musical time.");
        if (!validExactAutomationValue(envelope, target, value))
            return fail("Enter a finite value in the envelope's range.");
    }
    if (isSongTempo(target))
        return envelope.data && target.ownerId == track &&
               editSongTempo({{0, tick, writtenAutomationValue(target, value)}}, {}, "Add Breakpoint");
    RowIds rows(submitter_.store().db()); // one allocation context for the edit (DF-E16)
    AutomationIds ids;
    ids.lane = rows.next("automation_lanes");
    ids.data = rows.next("automation_data");
    ids.point = 1;
    return submitEdits(::adi::ui::addAutomationPoint(envelope, target, tick, value,
                                                     automationCurrent(target), ids, exactValue));
}
bool AdiRootComponent::moveAutomationPoint(std::int64_t track, std::uint64_t point, std::int64_t tick, double value,
                                          bool exactValue) {
    return moveAutomationPoint(track, automationTarget(track), point, tick, value, exactValue);
}
bool AdiRootComponent::moveAutomationPoint(std::int64_t track, const AutomationTarget &target, std::uint64_t point,
                                          std::int64_t tick, double value, bool exactValue) {
    const auto current = view_.current();
    if (!current)
        return false;
    if (automationMode_ && !automationTargetShown(track, target))
        return fail("That automation lane is no longer visible.");
    const auto envelope = envelopeOf(*current, target);
    if (isSongTempo(target)) {
        if (!envelope.data || target.ownerId != track)
            return false;
        for (auto changed : envelope.data->points)
            if (changed.id == point) {
                if (exactValue && (changed.time != tick || !validExactAutomationValue(envelope, target, value)))
                    return fail("Check the breakpoint and enter a value from 20 to 999 BPM.");
                changed.time = tick;
                changed.value = writtenAutomationValue(target, value);
                return editSongTempo({changed}, {}, exactValue ? "Edit Automation Point Value" : "Moving Breakpoints");
            }
        return false;
    }
    if (exactValue) {
        if (!envelope.lane || !envelope.data)
            return fail("That breakpoint is gone.");
        const auto &points = envelope.data->points;
        const auto found = std::find_if(points.begin(), points.end(), [point](const auto &entry) {
            return entry.id == point;
        });
        if (found == points.end() || found->time != tick)
            return fail("That breakpoint has changed. Open Edit Value again.");
        if (!validExactAutomationValue(envelope, target, value))
            return fail("Enter a finite value in the envelope's range.");
        const auto written = steppedAutomationValue(automationRange(target), value);
        return found->value == value || found->value == written ||
               submitEdits({editAutomationPointValue(envelope, *found, written)});
    }
    auto ops = ::adi::ui::moveAutomationPoint(envelope, target, point, tick, value);
    return !ops.empty() && submitEdits(std::move(ops));
}
bool AdiRootComponent::deleteAutomationPoint(std::int64_t track, std::uint64_t point) {
    return deleteAutomationPoint(track, automationTarget(track), point);
}
bool AdiRootComponent::deleteAutomationPoint(std::int64_t track, const AutomationTarget &target, std::uint64_t point) {
    const auto current = view_.current();
    if (!current)
        return false;
    if (automationMode_ && !automationTargetShown(track, target))
        return fail("That automation lane is no longer visible.");
    if (isSongTempo(target))
        return target.ownerId == track && envelopeOf(*current, target).data && point &&
               editSongTempo({}, {point}, "Delete Automation Point");
    auto ops = ::adi::ui::deleteAutomationPoint(envelopeOf(*current, target), point);
    return !ops.empty() && submitEdits(std::move(ops));
}

bool AdiRootComponent::submitAutomationMove(std::vector<OpRequest> requests,
                                          std::span<const TrackEnvelope> envelopes) {
    if (requests.empty())
        return false;
    auto &store = submitter_.store();
    auto &db = store.db();
    try {
        {
            std::optional<SQLite::Transaction> read;
            if (sqlite3_get_autocommit(db.getHandle()) != 0)
                read.emplace(db, SQLite::TransactionBehavior::DEFERRED);
            const auto head = OpJournal(store).headSeq();
            OpTransactionInputs inputs;
            for (const auto &envelope : envelopes) {
                const auto &lane = *envelope.lane;
                const auto &data = *envelope.data;
                const Payload laneKey{{"id", lane.id}};
                const Payload dataKey{{"lane_id", lane.id}, {"clip_id", nullptr}};
                auto laneRows = adi::detail::captureGuardRows(store, "automation_lanes", laneKey, 2);
                auto dataRows = adi::detail::captureGuardRows(store, "automation_data", dataKey, 2);
                if (laneRows.size() != 1 || dataRows.size() != 1)
                    return fail("That automation envelope changed during the drag.");
                const auto &row = laneRows.front();
                const auto &stored = dataRows.front();
                const auto &bytes = stored.at("data").get_binary();
                if (row.at("owner_kind") != lane.ownerKind || row.at("owner_id") != lane.ownerId ||
                    row.at("param_ref") != lane.paramRef || row.at("time_base") != lane.timeBase ||
                    row.at("min_value") != (lane.minValue ? Payload(*lane.minValue) : Payload(nullptr)) ||
                    row.at("max_value") != (lane.maxValue ? Payload(*lane.maxValue) : Payload(nullptr)) ||
                    stored.at("id") != data.id ||
                    !std::equal(bytes.begin(), bytes.end(), data.encoded.begin(), data.encoded.end(),
                                [](std::uint8_t storedByte, std::byte source) {
                                    return storedByte == std::to_integer<std::uint8_t>(source);
                                }))
                    return fail("That automation envelope changed during the drag.");
                inputs.rowGuards.push_back({"automation_lanes", laneKey, std::move(laneRows.front())});
                inputs.rowSetGuards.push_back({"automation_data", dataKey, std::move(dataRows)});
                const Payload rangesKey{{"data_id", data.id}};
                auto ranges = adi::detail::captureGuardRows(store, "automation_segment_ranges", rangesKey);
                inputs.rowSetGuards.push_back({"automation_segment_ranges", rangesKey, std::move(ranges)});
            }
            filter_scale::prepare(store, requests);
            requests.front().selBefore = session_.advisory();
            const auto captured = CapturedTransactionAccess::seal(appliedSource(store), head, requests,
                                                                   std::move(inputs));
            for (auto &request : requests)
                request.capturedTransaction = captured;
        }
        return edited(submitter_.submit(std::move(requests)));
    } catch (const std::exception &error) {
        return fail(error.what());
    }
}

bool AdiRootComponent::replaceAutomationRange(std::int64_t lane, std::int64_t begin, std::int64_t end,
                                              std::span<const automation::NativeSpliceKnot> knots, const char *label) {
    const auto current = view_.current();
    if (current && current->songTempo && lane == current->songTempo->id) {
        if (!current->tempo || knots.empty() || begin < 0 || end <= begin)
            return false;
        std::vector<engine::AutomationPointNode> points;
        std::vector<std::uint64_t> remove;
        engine::AutomationPointNode resume{0, end, current->tempo->bpmAt(end), 0.f, 0};
        bool atEnd = false;
        for (const auto &old : current->songTempo->envelopes.front()->points) {
            if (old.time < end) {
                resume.curve = old.curve;
                resume.tension = old.tension;
                if (old.id && old.time >= begin)
                    remove.push_back(old.id);
            } else if (old.time == end)
                atEnd = true;
        }
        std::optional<double> endValue;
        for (const auto &knot : knots) {
            const auto &p = knot.point;
            if (p.time == end) {
                endValue = p.value;
                continue;
            }
            if (p.time >= begin && p.time < end) {
                if (!points.empty() && points.back().time == p.time)
                    points.pop_back();
                points.push_back({0, p.time, p.value, p.tension, p.curve});
            }
        }
        if (endValue && !points.empty() && points.back().curve != 0 && *endValue != resume.value) {
            if (end - 1 > points.back().time)
                points.push_back({0, end - 1, *endValue, 0.f, 0});
            else {
                points.back().curve = 0;
                points.back().tension = 0.f;
            }
        }
        if (!atEnd)
            points.push_back(resume);
        return editSongTempo(std::move(points), std::move(remove), label);
    }
    auto edit = automation::prepareEnvelopeSplice(submitter_.store(), lane, begin, end, knots, editRate(),
                                                  automation::kSplicePointBudget, label, session_.advisory(), {}, true);
    if (!edit.ok)
        return fail(std::move(edit.error));
    return edited(submitter_.submit(std::move(edit.requests)));
}
bool AdiRootComponent::moveAutomationRange(std::int64_t lane, std::int64_t sourceBegin, std::int64_t sourceEnd,
                                           std::int64_t begin, std::int64_t end,
                                           std::span<const automation::NativeSpliceKnot> knots, const char *label) {
    if (sourceBegin == begin && sourceEnd == end)
        return replaceAutomationRange(lane, begin, end, knots, label);
    const auto current = view_.current();
    if (current && current->songTempo && lane == current->songTempo->id) {
        if (!current->tempo || knots.empty() || sourceBegin < 0 || sourceEnd <= sourceBegin ||
            begin < 0 || end <= begin)
            return false;
        std::vector<std::uint64_t> remove;
        std::map<std::int64_t, engine::AutomationPointNode> placed;
        engine::AutomationPointNode resumeEnd{0, end, current->tempo->bpmAt(end), 0.f, 0};
        engine::AutomationPointNode resumeSource{0, sourceEnd, current->tempo->bpmAt(sourceEnd), 0.f, 0};
        bool atEnd = false, atSourceEnd = false;
        for (const auto &old : current->songTempo->envelopes.front()->points) {
            if (old.time < end) {
                resumeEnd.curve = old.curve;
                resumeEnd.tension = old.tension;
            } else if (old.time == end)
                atEnd = true;
            if (old.time < sourceEnd) {
                resumeSource.curve = old.curve;
                resumeSource.tension = old.tension;
            } else if (old.time == sourceEnd)
                atSourceEnd = true;
            if (old.id && ((old.time >= sourceBegin && old.time < sourceEnd) ||
                           (old.time >= begin && old.time < end)))
                remove.push_back(old.id);
        }
        const double beforeVal = current->tempo->bpmAt(sourceBegin);
        const double afterVal = resumeSource.value;
        if (sourceBegin < begin || sourceBegin >= end)
            placed[sourceBegin] = {0, sourceBegin, beforeVal, 0.f, 1};
        if ((sourceEnd < begin || sourceEnd >= end) && !atSourceEnd)
            placed[sourceEnd] = resumeSource;
        if (end > sourceBegin && end < sourceEnd) {
            const double phase = static_cast<double>(end - sourceBegin) / static_cast<double>(sourceEnd - sourceBegin);
            resumeEnd = {0, end, std::lerp(beforeVal, afterVal, phase), 0.f, 1};
            atEnd = false;
        }
        for (const auto &knot : knots) {
            const auto &p = knot.point;
            if (p.time >= begin && p.time < end)
                placed[p.time] = {0, p.time, p.value, p.tension, p.curve};
        }
        if (!atEnd && !placed.contains(end))
            placed[end] = resumeEnd;
        std::vector<engine::AutomationPointNode> points;
        points.reserve(placed.size());
        for (auto &[tick, point] : placed) {
            (void)tick;
            points.push_back(point);
        }
        return editSongTempo(std::move(points), std::move(remove), label);
    }
    auto edit = automation::prepareEnvelopeMove(submitter_.store(), lane, sourceBegin, sourceEnd, begin, end, knots,
                                                editRate(), automation::kSplicePointBudget, label, session_.advisory(),
                                                true);
    if (!edit.ok)
        return fail(std::move(edit.error));
    return edited(submitter_.submit(std::move(edit.requests)));
}
bool AdiRootComponent::insertAutomationKnot(std::int64_t track, const AutomationTarget &target, std::int64_t tick) {
    const auto current = view_.current();
    if (current == nullptr || current->findTrack(track) == nullptr)
        return fail("That track is gone.");
    if (automationMode_ && !automationTargetShown(track, target))
        return fail("That automation lane is no longer visible.");
    const auto envelope = envelopeOf(*current, target);
    if (envelope.lane == nullptr || envelope.data == nullptr || !editableEnvelope(envelope))
        return fail("Adding a breakpoint to a segment requires an envelope in musical time.");
    // A stepped lane holds each breakpoint's value to the next whatever curve the segment stores: the window
    // draws it held and the engine plays it held. The breakpoint goes in at that held value, as a click adds
    // one, so nothing heard or drawn changes.
    if (target.stepped) {
        const auto heldValue = envelopeValue(*envelope.data, tick, true, automationFloor(target));
        return heldValue ? addAutomationPoint(track, target, tick, *heldValue) : fail("That segment is gone.");
    }
    if (isSongTempo(target) && current->tempo) {
        engine::AutomationPointNode knot{0, tick, current->tempo->bpmAt(tick), 0.f, 0};
        for (const auto &old : envelope.data->points)
            if (old.time <= tick) {
                knot.curve = old.curve;
                knot.tension = old.tension;
            }
        return editSongTempo({knot}, {}, "Add Breakpoint");
    }
    auto edit = automation::prepareEnvelopeKnot(submitter_.store(), envelope.lane->id, tick, editRate(),
                                                "Add Breakpoint", session_.advisory());
    if (!edit.ok)
        return fail(std::move(edit.error));
    return edited(submitter_.submit(std::move(edit.requests)));
}
bool AdiRootComponent::simplifyAutomationRange(std::int64_t lane, std::int64_t begin, std::int64_t end,
                                               double tolerance) {
    if (const auto snapshot = current(); snapshot && snapshot->songTempo && lane == snapshot->songTempo->id) {
        // Tempo is interpolated in ticks. Use that axis for the fitter too.
        std::vector<automation::SpliceKnot> original;
        for (const auto &point : snapshot->songTempo->envelopes.front()->points)
            original.push_back({{point.time, point.value, point.tension, point.curve, 0, 0, point.id},
                                point.time, {}, {}});
        const auto plan = automation::planEnvelopeSimplification(original, {{begin, begin, {}}, {end, end, {}}}, tolerance);
        if (!plan.ok)
            return fail(plan.error);
        std::vector<std::uint64_t> remove;
        for (std::size_t i = 1; i < plan.knots.size(); ++i) {
            const auto &left = plan.knots[i - 1];
            // Keep any run which the fitter could only replace by an unsupported curve.
            if (left.knot.point.curve > 1)
                continue;
            for (auto j = left.pointOrigin.index + 1; j < plan.knots[i].pointOrigin.index; ++j)
                remove.push_back(original[j].point.point_id);
        }
        return remove.empty() || editSongTempo({}, std::move(remove), "Simplify Envelope");
    }
    auto edit = automation::prepareSimplifyEnvelope(submitter_.store(), lane, begin, end, editRate(),
                                                    tolerance, session_.advisory());
    if (!edit.ok)
        return fail(std::move(edit.error));
    return edit.requests.empty() || edited(submitter_.submit(std::move(edit.requests)));
}
bool AdiRootComponent::transformAutomationRange(std::int64_t lane, const edit::AutomationTransform &transform,
                                                const char *label) {
    const auto snapshot = current();
    if (snapshot && snapshot->tempo && snapshot->songTempo && lane == snapshot->songTempo->id) {
        const auto from = transform.sourceBegin, to = transform.sourceEnd;
        const auto begin = transform.destinationBegin, end = transform.destinationEnd;
        if (from < 0 || begin < 0 || to <= from || end <= begin)
            return false;
        const auto leftShift = begin - from;
        const bool pushEarlier = transform.pushLater && leftShift != 0;
        const auto delta = end - to;
        std::vector<std::uint64_t> remove;
        std::vector<engine::AutomationPointNode> points;
        const auto first = std::min(from, begin), last = std::max(to, end);
        engine::AutomationPointNode resume{0, last, snapshot->tempo->bpmAt(last), 0.f, 0};
        engine::AutomationPointNode pushBoundary{0, end, snapshot->tempo->bpmAt(to), 0.f, 0};
        bool atLast = false, atTo = false;
        const bool clipAtZero = pushEarlier && leftShift < 0 && -leftShift < from;
        engine::AutomationPointNode cutZero{0, 0, clipAtZero ? snapshot->tempo->bpmAt(-leftShift) : 120., 0.f, 0};
        bool hasAuthoredBeforeCut = false, exactAtCut = false;
        for (auto point : snapshot->songTempo->envelopes.front()->points) {
            if (point.time < last) {
                resume.curve = point.curve;
                resume.tension = point.tension;
            } else if (point.time == last)
                atLast = true;
            if (point.time < to) {
                pushBoundary.curve = point.curve;
                pushBoundary.tension = point.tension;
            } else if (point.time == to)
                atTo = true;
            if (clipAtZero && point.time <= -leftShift) {
                cutZero.curve = point.curve;
                cutZero.tension = point.tension;
                if (point.id)
                    hasAuthoredBeforeCut = true;
                if (point.time == -leftShift)
                    exactAtCut = true;
            }
            if (pushEarlier && point.time < from) {
                if (!point.id)
                    continue;
                if (leftShift > 0) {
                    if (point.time > std::numeric_limits<std::int64_t>::max() - leftShift)
                        return false;
                    if (point.time == 0)
                        points.push_back({0, 0, point.value, 0.f, 0});
                    point.time += leftShift;
                    points.push_back(point);
                } else if (point.time < -leftShift) {
                    remove.push_back(point.id);
                } else {
                    point.time += leftShift;
                    points.push_back(point);
                }
                continue;
            }
            if (point.time < first || !point.id)
                continue;
            if (transform.pushLater && point.time >= to) {
                if (delta > 0 && point.time > std::numeric_limits<std::int64_t>::max() - delta)
                    return false;
                point.time += delta;
                points.push_back(point);
            } else if (point.time < last)
                remove.push_back(point.id);
        }
        if (clipAtZero && !exactAtCut && (hasAuthoredBeforeCut || cutZero.curve != 0 || cutZero.value != 120.))
            points.push_back(cutZero);
        const auto scaleValue = [&](double value, double phase, bool &ok) {
            if (!transform.values)
                return value;
            const auto &v = *transform.values;
            if (!(v.maximum > v.minimum)) {
                ok = false;
                return value;
            }
            const auto low = std::lerp(v.leftMinimum, v.rightMinimum, phase);
            const auto high = std::lerp(v.leftMaximum, v.rightMaximum, phase);
            const auto level = std::clamp((value - v.minimum) / (v.maximum - v.minimum), 0., 1.);
            return std::clamp(std::lerp(low, high, level), kMinTempo, kMaxTempo);
        };
        bool valid = true;
        double endValue = scaleValue(snapshot->tempo->bpmAt(to), 1., valid);
        if (!valid)
            return false;
        for (const auto &knot : tempoSpan(*snapshot, from, to)) {
            const auto &p = knot.point;
            const auto phase = static_cast<double>(p.time) / static_cast<double>(to - from);
            const auto offset = std::round(phase * static_cast<double>(end - begin));
            const auto value = scaleValue(p.value, phase, valid);
            if (!valid)
                return false;
            if (offset >= static_cast<double>(end - begin)) {
                endValue = value;
                continue;
            }
            const auto tick = begin + static_cast<std::int64_t>(offset);
            if (p.time == 0 && !pushEarlier && first < begin)
                points.push_back({0, first, value, 0.f, 0});
            if (!points.empty() && points.back().time == tick)
                points.pop_back();
            points.push_back({0, tick, value, p.tension, p.curve});
        }
        if (transform.pushLater) {
            if (!atTo)
                points.push_back(pushBoundary);
        } else {
            if (end < last)
                points.push_back({0, end, endValue, 0.f, 0});
            if (!atLast)
                points.push_back(resume);
        }
        return editSongTempo(std::move(points), std::move(remove), label);
    }
    auto prepared = edit::prepareAutomationTransform(submitter_.store(), lane, transform, editRate(), label,
                                                     session_.advisory());
    if (!prepared.ok)
        return fail(std::move(prepared.error));
    return !prepared.requests.empty() && edited(submitter_.submit(std::move(prepared.requests)));
}
bool AdiRootComponent::drawAutomationStroke(std::int64_t track, const AutomationTarget &target,
                                           std::int64_t begin, std::int64_t end,
                                           const std::map<std::int64_t, double> &points, bool stepped,
                                           std::uint64_t generation, const std::set<std::int64_t> &held) {
    const auto current = view_.committed();
    if (!automationMode_ || !current || !current->tempo || !current->findTrack(track) ||
        generation != view_.committedGeneration() || !automationTargetShown(track, target))
        return fail("The automation target changed during the stroke.");
    if (points.empty() || begin < 0 || points.begin()->first != begin || points.rbegin()->first >= end)
        return false;
    const auto env = envelopeOf(*current, target);
    if (isSongTempo(target) && !env.data)
        return false;
    if (!editableEnvelope(env))
        return fail("This envelope uses absolute time.");
    const std::uint8_t curve = stepped || target.stepped ? 0 : 1;
    const auto valueAt = [&](double value) { return writtenAutomationValue(target, value); };
    constexpr const char *label = "Draw Envelope";
    std::vector<automation::NativeSpliceKnot> drawn;
    // SC-550: keep one bend wherever it stays within 4% of the drawn lane height. On a fader
    // that height follows the same meter scale as playback (SC-513).
    if (curve == 1 && held.empty() && points.size() > 2) {
        const auto range = automationRange(target);
        struct Sample { std::int64_t tick; double value, height; };
        std::vector<Sample> samples;
        samples.reserve(points.size());
        for (const auto &[tick, value] : points) {
            const auto written = valueAt(value);
            samples.push_back({tick, written, automationLevel(range, written)});
        }
        // Fit left to right. Stack only the pending ends so a long jagged stroke can't exhaust the call stack.
        std::vector<std::size_t> ends{samples.size() - 1};
        std::size_t first = 0;
        while (!ends.empty()) {
            const auto last = ends.back();
            const auto &a = samples[first], &b = samples[last];
            const auto width = static_cast<double>(b.tick - a.tick);
            // ADI's unit Bezier has area 1/2 - t/3 (ADR-0159 d4).
            double area = 0.;
            for (auto i = first + 1; i <= last; ++i)
                area += static_cast<double>(samples[i].tick - samples[i - 1].tick) *
                        (samples[i].height + samples[i - 1].height - 2 * a.height) / 2;
            float fitted = a.height == b.height ? 0.f : static_cast<float>(
                std::clamp(1.5 - 3 * area / width / (b.height - a.height), -1., 1.));
            if (std::abs(fitted) < 1e-3f)
                fitted = 0.f;
            const auto bend = fitted == 0.f ? curve : static_cast<std::uint8_t>(engine::CurveShape::Bezier);
            double worst = .04;
            auto split = last;
            for (auto i = first + 1; i < last; ++i) {
                const auto x = static_cast<double>(samples[i].tick - a.tick) / width;
                const auto error = std::abs(engine::curveValue(a.height, b.height, x, bend, fitted) - samples[i].height);
                if (error > worst) {
                    worst = error;
                    split = i;
                }
            }
            if (split != last) {
                ends.push_back(split);
                continue;
            }
            drawn.push_back({{a.tick, a.value, fitted, bend, 0, 0, 0}, {}});
            first = last;
            ends.pop_back();
        }
        drawn.push_back({{samples.back().tick, samples.back().value, 0.f, curve, 0, 0, 0}, {}});
    } else {
        for (const auto &[tick, value] : points) {
            const auto kind = held.contains(tick) ? std::uint8_t{0} : curve;
            drawn.push_back({{tick, valueAt(value), 0.f, kind, 0, 0, 0}, {}});
        }
    }
    if (env.lane) {
        // A mouse click at a close zoom can span less than one rendered
        // sample. Give the stroke at least one sample before splicing.
        const auto rate = editRate();
        const auto at = current->tempo->ticksToSeconds(begin) * rate;
        const auto until = current->tempo->ticksToSeconds(end) * rate;
        if (!std::isfinite(at) || !std::isfinite(until) || until > (std::int64_t{1} << 50))
            return fail("The automation stroke is beyond the timeline range.");
        if (std::llround(until) <= std::llround(at))
            end = std::max(end, current->tempo->secondsToTicks(static_cast<double>(std::llround(at) + 1) / rate));
        drawn.push_back({{end, drawn.back().point.value, 0.f, curve, 0, 0, 0}, {}});
        return replaceAutomationRange(env.lane->id, begin, end, drawn, label);
    }

    RowIds rows(submitter_.store().db());
    const auto lane = rows.next("automation_lanes");
    const auto base = valueAt(automationCurrent(target));
    auto knots = Payload::array();
    std::uint64_t pointId = 1;
    auto addPoint = [&](std::int64_t tick, double value, std::uint8_t kind, float tension = 0.f) {
        knots.push_back({{"id", pointId++}, {"time", tick}, {"value", value}, {"curve", kind},
                         {"tension", static_cast<double>(tension)}});
    };
    if (begin > 0)
        addPoint(0, base, 0);
    for (const auto &knot : drawn)
        addPoint(knot.point.time, knot.point.value, knot.point.curve, knot.point.tension);
    if (drawn.back().point.curve != 0 && points.rbegin()->first < end - 1)
        addPoint(end - 1, valueAt(points.rbegin()->second), 0);
    addPoint(end, base, 0);
    auto create = automation::createLane(automationLaneSpec(target, base, lane));
    auto write = automation::writePoints(rows.next("automation_data"), lane, nullptr, std::move(knots));
    create.label = write.label = label;
    return submitEdits({std::move(create), std::move(write)});
}

namespace {
std::vector<std::int64_t> matchingAutomation(const engine::Snapshot &snapshot, std::string_view kind,
                                             std::int64_t owner, std::string_view param = {}) {
    std::vector<std::int64_t> ids;
    for (const auto &lane : snapshot.automationLanes)
        if (lane && lane->ownerKind == kind && lane->ownerId == owner &&
            (param.empty() || automation_override_detail::sameParam(kind, lane->paramRef, param)))
            ids.push_back(lane->id);
    return ids;
}
}

bool AdiRootComponent::canDeleteShownAutomation() const {
    const auto current = view_.current();
    if (!current || clipView.notes.hasContext() || submitter_.store().readOnly())
        return false;
    const auto target = arrangement.canvas.automationCommandTarget();
    return target && !matchingAutomation(*current, target->ownerKind, target->ownerId, target->paramRef).empty();
}

bool AdiRootComponent::deleteAutomationLanes(const std::vector<std::int64_t> &ids, const char *label) {
    if (ids.empty())
        return false;
    std::vector<OpRequest> requests;
    requests.reserve(ids.size());
    const auto current = view_.current();
    for (const auto id : ids) {
        const auto *lane = current ? current->findAutomationLane(id) : nullptr;
        auto op = lane && lane->visible ? automation::clearLane(id) : automation::deleteLane(id);
        op.label = label;
        requests.push_back(std::move(op));
    }
    return submitEdits(std::move(requests));
}

void AdiRootComponent::deleteControlAutomation(const AutomationTarget &target) {
    const auto snapshot = view_.current();
    if (!snapshot || submitter_.store().readOnly())
        return;
    const auto ids = matchingAutomation(*snapshot, target.ownerKind, target.ownerId, target.paramRef);
    if (!ids.empty())
        deleteAutomationLanes(ids, "Delete Automation");
}

void AdiRootComponent::addAutomationDeleteItem(juce::PopupMenu &menu, const AutomationTarget &target,
                                                juce::String shortcut) {
    const auto current = view_.current();
    if (!current || submitter_.store().readOnly() ||
        matchingAutomation(*current, target.ownerKind, target.ownerId, target.paramRef).empty())
        return;
    juce::PopupMenu::Item entry("Delete Automation");
    entry.shortcutKeyDescription = std::move(shortcut);
    entry.action = [safe = SafePointer<AdiRootComponent>(this), target] {
        if (safe)
            safe->deleteControlAutomation(target);
    };
    menu.addItem(std::move(entry));
}

std::vector<std::int64_t> AdiRootComponent::trackAutomationLanes(std::int64_t track) {
    std::vector<std::int64_t> ids;
    const auto current = view_.current();
    if (!current || !current->findTrack(track) || current->automationLanes.empty())
        return ids;
    SQLite::Statement query(submitter_.store().db(), R"sql(
        WITH RECURSIVE track_devices(id) AS (
            SELECT d.id FROM devices d JOIN device_chains c ON c.id=d.chain_id WHERE c.track_id=?1
            UNION
            SELECT d.id FROM devices d JOIN device_chains c ON c.id=d.chain_id
                JOIN track_devices parent ON parent.id=c.parent_device_id
        )
        SELECT id FROM automation_lanes
        WHERE (owner_kind='track' AND owner_id=?1)
           OR (owner_kind='device' AND owner_id IN track_devices)
           OR (owner_kind='routing' AND owner_id IN (SELECT id FROM routing
                                                    WHERE src_kind='track' AND src_id=?1))
        ORDER BY id
    )sql");
    query.bind(1, track);
    while (query.executeStep())
        ids.push_back(query.getColumn(0).getInt64());
    return ids;
}

void AdiRootComponent::addTrackAutomationDeleteItem(juce::PopupMenu &menu, std::int64_t track) {
    if (submitter_.store().readOnly() || trackAutomationLanes(track).empty())
        return;
    menu.addItem("Delete All Automation", [safe = SafePointer<AdiRootComponent>(this), track] {
        if (safe)
            safe->deleteAutomationLanes(safe->trackAutomationLanes(track), "Delete All Automation");
    });
}

void AdiRootComponent::addDeviceAutomationDeleteItem(juce::PopupMenu &menu, std::int64_t device) {
    const auto current = view_.current();
    if (!current || submitter_.store().readOnly() || matchingAutomation(*current, "device", device).empty())
        return;
    menu.addItem("Delete All Automation", [safe = SafePointer<AdiRootComponent>(this), device] {
        if (safe)
            if (const auto snapshot = safe->view_.current())
                safe->deleteAutomationLanes(matchingAutomation(*snapshot, "device", device), "Delete All Automation");
    });
}

bool AdiRootComponent::setSoloInPlace(bool on) {
    // Live's Solo in Place (manual 18.6): one project field for the Solo button's menu and the
    // Options menu's entry (#412, N23), from the CURRENT cell (ADR-0201). The op is outside undo, as
    // the catalogue says, and saved with the project, so no undo step is made and nothing is said;
    // the session re-reads the project after it (afterEdit), so the next solo sounds as the field
    // says. Follow is not paused: nothing in the arrangement moved.
    const auto current = view_.current();
    if (!current)
        return fail("Solo in Place needs an open project.");
    auto edit = soloInPlaceEdit(*current, on);
    if (edit.ops.empty())
        return true;
    if (const auto result = submitter_.submit(std::move(edit.ops)); !result)
        return fail(result.error);
    if (afterEdit)
        afterEdit();
    error_.clear();
    dirty_.mark(DirtySet::All);
    return true;
}
// What every cue op shares (MX-08): a transport op outside undo, the session re-reading the project
// after it, nothing said; Follow is not paused, nothing in the arrangement moved.
bool AdiRootComponent::submitCue(TrackEdit edit, const char *needs) {
    if (!view_.current())
        return fail(needs);
    if (!edit.refusal.empty())
        return fail(edit.refusal);
    if (edit.ops.empty())
        return true;
    if (const auto result = submitter_.submit(std::move(edit.ops)); !result)
        return fail(result.error);
    if (afterEdit)
        afterEdit();
    error_.clear();
    dirty_.mark(DirtySet::All);
    return true;
}
bool AdiRootComponent::cueSwitchesAvailable() const {
    if (physicalOutputChannels) {
        const auto channels = physicalOutputChannels();
        return channels && hasSeparateCueOutput(*channels, submitter_.store());
    }
    return externalAudioOutputs && externalAudioOutputs().size() >= 2;
}
bool AdiRootComponent::setCueMode(bool cue) {
    const auto current = view_.current();
    if (current && !cueSwitchesAvailable())
        return false;
    return submitCue(current ? cueModeEdit(*current, cue) : TrackEdit{}, "Cue Switches need an open project.");
}
bool AdiRootComponent::cueTrack(std::int64_t track) {
    // A Cue button toggles its own track only: Live's Exclusive Solo is solo's, and whether Live's Cue
    // is exclusive is to be read on Live 12 (PROVISIONAL, MX-08).
    const auto current = view_.current();
    return submitCue(current ? cueTrackEdit(*current, track, !cued(*current, track)) : TrackEdit{},
                     "Cueing needs an open project.");
}
bool AdiRootComponent::setCueVolume(double db, bool undoable) {
    const auto current = view_.current();
    auto edit = current ? cueVolumeEdit(*current, db) : TrackEdit{};
    if (undoable && !edit.ops.empty())
        edit.ops.front().opType = "cue.changeVolume";
    return submitCue(std::move(edit), "Cue Volume needs an open project.");
}
bool AdiRootComponent::setMainOutput(int firstChannel, bool mono) {
    const auto current = view_.current();
    return submitCue(current ? mainOutputEdit(*current, firstChannel, mono) : TrackEdit{}, "Main Out needs an open project.");
}
bool AdiRootComponent::setCueOutput(int firstChannel, bool mono) {
    const auto current = view_.current();
    return submitCue(current ? cueOutputEdit(*current, firstChannel, mono) : TrackEdit{}, "Cue Out needs an open project.");
}
bool AdiRootComponent::restoreHistoryHead(std::optional<std::int64_t> head) {
    return restoreHistory([this, head] {
        return submitter_.restoreHistoryHead(head, juce::Time::currentTimeMillis() * 1000);
    }, [this, head] {
        return restoreStoredHistory && restoreStoredHistory(HistoryHeadTarget{head});
    });
}
bool AdiRootComponent::restoreStep(std::int64_t txnId) {
    const auto timeline = submitter_.timeline();
    if (!timeline.error.empty())
        return fail(timeline.error);
    const auto step = std::find_if(timeline.steps.begin(), timeline.steps.end(), [txnId](const auto &entry) {
        return entry.step.txnId == txnId;
    });
    if (step == timeline.steps.end())
        return fail("That step is no longer in the history.");
    return restoreHistoryHead(step->step.lastSeq);
}
bool AdiRootComponent::restoreHistory(const std::function<History::Result()> &restore,
                                     const std::function<bool()> &reload) {
    if (recordingHoldsHistory())
        return fail(kRecordingHistoryMessage);
    if (!commitInfoText())
        return false;
    clipView.cancelTool();
    mixViewPanel.stack.cancelInteractions();
    devices.cancelDrags();
    transport.cancelDrags();
    grooves.cancelDrags();
    mixer.cancelDrags();
    mixerView.cancelDrags();
    arrangement.cancelDrags();
    clipView.cancelDrags();
    if (!settleHeldEdits())
        return false;
    const auto result = restore();
    if (result.sessionReloadRequired && reload())
        return true;
    if (!result.ok)
        return fail(result.error.empty() ? "That step could not be restored." : result.error);
    clipView.cancelMarkerDrag();
    arrangement.followPaused = true; // as an undo pauses it
    if (afterEdit)
        afterEdit();
    reconcileSelection(true);
    refreshHistoryControls();
    commands_.manager.commandStatusChanged();
    error_.clear();
    dirty_.mark(DirtySet::All);
    return true;
}
bool AdiRootComponent::submitTransport(LoopEdit edit) {
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (edit.ops.empty())
        return true;
    if (isRecording() && changesRecordingWindow(edit.ops))
        return fail(kRecordingLoopMessage);
    if (const auto result = submitter_.submit(std::move(edit.ops)); !result)
        return fail(result.error);
    if (afterEdit)
        afterEdit();
    commands_.manager.commandStatusChanged();
    error_.clear();
    dirty_.mark(DirtySet::All);
    return true;
}
bool AdiRootComponent::setMetronome(bool on) {
    // From the CURRENT cell (ADR-0201), so a switch clicked in one window and O in another agree.
    const auto current = view_.current();
    if (!current)
        return fail("The metronome needs an open project.");
    return submitTransport(::adi::ui::setMetronome(current->transport, on));
}
bool AdiRootComponent::toggleMetronome() {
    const auto current = view_.current();
    return setMetronome(!(current && current->transport.metronome));
}
bool AdiRootComponent::toggleMetronomeWhileRecording() {
    const auto current = view_.current();
    if (!current)
        return fail("The metronome needs an open project.");
    return submitTransport(::adi::ui::setMetronomeOptions({{"recordingOnly", !current->transport.metronomeOptions.recordingOnly}}));
}
bool AdiRootComponent::setCpuOverloadWarning(bool on) {
    auto &settings = commands_.writableSettings();
    std::string why;
    return (settings.set("audio.warnOnCurrentCpuOverload", on, {}, why) && settings.save(why)) || fail(why);
}
bool AdiRootComponent::setMetronomeRhythm(MetronomeRhythm rhythm) {
    const auto current = view_.current();
    if (!current)
        return fail("The metronome needs an open project.");
    return current->transport.metronomeOptions.rhythm == rhythm ||
           submitTransport(::adi::ui::setMetronomeOptions({{"rhythm", static_cast<int>(rhythm)}}));
}
bool AdiRootComponent::setMetronomeSound(MetronomeSound sound) {
    const auto current = view_.current();
    if (!current)
        return fail("The metronome needs an open project.");
    return current->transport.metronomeOptions.sound == sound ||
           submitTransport(::adi::ui::setMetronomeOptions({{"sound", static_cast<int>(sound)}}));
}
bool AdiRootComponent::setMetronomeLevel(double db) {
    const auto current = view_.current();
    if (!current)
        return fail("The metronome needs an open project.");
    if (std::abs(current->transport.metronomeOptions.levelDb - db) < 1e-9)
        return true;
    auto edit = ::adi::ui::setMetronomeOptions({{"levelDb", db}});
    edit.ops.front().opType = "transport.setMetronomeLevel";
    edit.ops.front().label = "Change Metronome Level";
    return submitTransport(std::move(edit));
}
bool AdiRootComponent::setCountIn(int bars) {
    const auto current = view_.current();
    if (!current)
        return fail("Count-in needs an open project.");
    return submitTransport(::adi::ui::setCountIn(current->transport, bars));
}
bool AdiRootComponent::togglePunch(bool start) {
    const auto current = view_.current();
    if (!current)
        return fail("Punch-In and Punch-Out need an open project.");
    const auto &t = current->transport;
    return submitTransport(setPunch(t, start ? !t.punchIn : t.punchIn, start ? t.punchOut : !t.punchOut));
}
bool AdiRootComponent::clickLoopSwitch() {
    const auto &selection = arrangement.geometry.selection;
    if (selection.start != selection.end && selection.clip == 0 && selection.pickedClips.empty() &&
        flag(commands_.settings(), "transport.loopSwitchTakesSelection", false))
        return loopSelection();
    return toggleLoop();
}
bool AdiRootComponent::toggleLoop() {
    const auto current = view_.current();
    if (!current)
        return fail("The loop needs an open project.");
    const auto &t = current->transport;
    return submitTransport(setLoop(t, !t.loopEnabled, loopOf(t)));
}
bool AdiRootComponent::setLoopRange(LoopRange range) {
    return setLoopRange(range, std::nullopt);
}
bool AdiRootComponent::setLoopRange(LoopRange range, std::optional<bool> enabled) {
    const auto current = view_.current();
    if (!current)
        return fail("The loop needs an open project.");
    return submitTransport(setLoop(current->transport, enabled.value_or(current->transport.loopEnabled), range));
}
bool AdiRootComponent::loopSelection() {
    const auto current = view_.current();
    if (!current)
        return fail("The loop needs an open project.");
    // The time selection, else the selected clips' span; neither, the loop toggles where it is.
    const auto &sel = arrangement.geometry.selection;
    std::optional<LoopRange> selected;
    if (sel.end != sel.start) {
        selected = LoopRange{std::min(sel.start, sel.end), std::max(sel.start, sel.end)};
    } else if (sel.clip != 0) {
        std::int64_t from = 0, to = 0;
        bool any = false;
        for (const auto &t : current->tracks)
            for (const auto &c : t->clips)
                if (c->id == sel.clip || std::find(sel.pickedClips.begin(), sel.pickedClips.end(), c->id) != sel.pickedClips.end()) {
                    from = any ? std::min(from, c->posTicks) : c->posTicks;
                    to = any ? std::max(to, c->posTicks + c->lengthTicks) : c->posTicks + c->lengthTicks;
                    any = true;
                }
        if (any)
            selected = LoopRange{from, to};
    }
    if (!submitTransport(::adi::ui::loopSelection(current->transport, selected)))
        return false;
    arrangement.scrub.repaint();
    return true;
}
bool AdiRootComponent::braceKey(BraceKey key, bool command) {
    const auto current = view_.current();
    if (!current)
        return fail("The loop needs an open project.");
    const auto &geometry = arrangement.geometry;
    const auto to = ::adi::ui::braceKey(loopOf(current->transport), key, command,
                                        [&geometry](std::int64_t tick, bool forward) { return geometry.nextGridLine(tick, forward); });
    return !to || setLoopRange(*to);
}
bool AdiRootComponent::setLoopStartAt(const std::string &text) {
    const auto current = view_.current();
    if (!current)
        return fail("The loop needs an open project.");
    return submitTransport(typeLoopStart(current->transport, text, current->meters));
}
bool AdiRootComponent::setLoopLengthAt(const std::string &text) {
    const auto current = view_.current();
    if (!current)
        return fail("The loop needs an open project.");
    return submitTransport(typeLoopLength(current->transport, text, current->meters));
}
bool AdiRootComponent::linkLoopToSelection() {
    const auto &sel = arrangement.geometry.selection;
    if (!commands_.linkLoopToSelection() || sel.end == sel.start || sel.clip != 0 || !sel.pickedClips.empty())
        return true;
    return setLoopRange({std::min(sel.start, sel.end), std::max(sel.start, sel.end)});
}
ExportRange AdiRootComponent::arrangementRange() const {
    const auto current = view_.current();
    if (!current)
        return {};
    SongEnd end;
    for (const auto &t : current->tracks)
        for (const auto &c : t->clips)
            if (current->tempo)
                end.include(*c);
            else
                end.ticks = std::max(end.ticks, c->posTicks + c->lengthTicks);
    for (const auto &l : locatorsOf(*current))
        end.ticks = std::max(end.ticks, l.pos);
    if (end.ns == 0 || !current->tempo)
        return {0, end.ticks};
    return {0, end.position(*current->tempo, current->sampleRate), end};
}
std::int64_t AdiRootComponent::arrangementEnd() const {
    return arrangementRange().length;
}
bool AdiRootComponent::jumpTo(std::int64_t tick) {
    // While playing, playback jumps there (manual 6.4); while stopped, the insert marker goes there.
    if (playing_) {
        if (!locate(tick))
            return fail("The project has no tempo map to locate in.");
        return true;
    }
    arrangement.placeInsertMarker(tick, true);
    return true;
}
bool AdiRootComponent::addLocatorAt(std::int64_t pos, bool select) {
    const auto current = view_.current();
    if (!current)
        return fail("Locators need an open project.");
    auto edit = addLocator(*current, pos);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (!submitEdits(std::move(edit.ops)))
        return false;
    if (select) {
        arrangement.selectedLocator = edit.id;
        arrangement.selectedMeter = -1;
        arrangement.loopSelected = false;
    }
    arrangement.scrub.repaint();
    return true;
}
std::int64_t AdiRootComponent::stoppedSetLocatorTick() const noexcept {
    const auto &sel = arrangement.geometry.selection;
    return sel.start != sel.end ? std::min(sel.start, sel.end) : sel.insert;
}
bool AdiRootComponent::setLocatorDeletes() const noexcept {
    if (playing_ || arrangement.selectedLocator == 0)
        return false;
    const auto *snapshot = reader_->get();
    const auto *marker = snapshot != nullptr ? snapshot->findMarker(arrangement.selectedLocator) : nullptr;
    // A locator selected at a former play position can stay highlighted after Stop.
    return marker != nullptr && marker->kind == "position" && marker->timeBase == 0 && marker->posTicks &&
           (*marker->posTicks == stoppedSetLocatorTick() || *marker->posTicks == timelineTick());
}
bool AdiRootComponent::setLocator() {
    if (setLocatorDeletes())
        return deleteLocator(arrangement.selectedLocator);
    // The running button marks the playhead and keeps the current selection. Global launch
    // quantization arrives with the Session View's launch settings (ADR-0203 d10).
    return playing_ ? addLocatorAt(timelineTick(), false) : addLocatorAt(stoppedSetLocatorTick());
}
bool AdiRootComponent::toggleSongStart(std::int64_t tick) {
    const auto current = view_.current();
    if (!current)
        return fail("Song start needs an open project.");
    OpRequest request;
    request.opType = "transport.setSongStart";
    request.payload = {{"on", current->transport.songStartTicks != tick}, {"start", tick}};
    LoopEdit edit;
    edit.ops.push_back(std::move(request));
    return submitTransport(std::move(edit));
}
bool AdiRootComponent::jumpLocator(bool forward, bool selectTarget) {
    const auto current = view_.current();
    if (!current)
        return fail("Locators need an open project.");
    auto &sel = arrangement.geometry.selection;
    const auto from = playing_ ? timelineTick() : sel.insert;
    const auto locators = locatorsOf(*current);
    const auto to = nextLocator(locators, from, forward);
    // Past the first or the last locator, the arrangement's start or end (manual 6.4).
    const auto tick = to ? *to : forward ? arrangementEnd() : 0;
    if (!jumpTo(tick))
        return false;
    if (selectTarget) {
        const auto *locator = to ? locatorAt(locators, *to) : nullptr;
        arrangement.selectedLocator = locator != nullptr ? locator->id : 0;
        arrangement.selectedMeter = -1;
        arrangement.loopSelected = false;
        arrangement.takeSelection.reset();
        arrangement.canvas.clearAutomationSelection();
        if (playing_) {
            sel.clearMaterial();
            arrangement.follow(tick, true);
            arrangement.changed();
        }
        arrangement.canvas.repaint();
        arrangement.scrub.repaint();
        focusIfShowing(arrangement.canvas);
    }
    return true;
}
bool AdiRootComponent::deleteLocator(std::int64_t id) {
    const auto current = view_.current();
    if (!current)
        return fail("Locators need an open project.");
    auto edit = ::adi::ui::deleteLocator(*current, id);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (!submitEdits(std::move(edit.ops)))
        return false;
    arrangement.selectedLocator = 0;
    arrangement.scrub.repaint();
    return true;
}
bool AdiRootComponent::moveLocator(std::int64_t id, std::int64_t to) {
    const auto current = view_.current();
    if (!current)
        return fail("Locators need an open project.");
    auto edit = ::adi::ui::moveLocator(*current, id, to);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (!submitEdits(std::move(edit.ops)))
        return false;
    arrangement.scrub.repaint();
    return true;
}
bool AdiRootComponent::renameLocator(std::int64_t id, const std::string &name) {
    const auto current = view_.current();
    if (!current)
        return fail("Locators need an open project.");
    auto edit = ::adi::ui::renameLocator(*current, id, name);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    return submitEdits(std::move(edit.ops));
}
bool AdiRootComponent::setLocatorInfo(std::int64_t id, const std::string &text) {
    const auto current = view_.current();
    if (!current)
        return fail("Locators need an open project.");
    auto edit = ::adi::ui::setLocatorInfo(*current, id, text);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    return submitEdits(std::move(edit.ops));
}
bool AdiRootComponent::loopToNextLocator(std::int64_t id) {
    // Loop to Next Locator (manual 6.4): the loop on, from this locator to the next, or to the
    // arrangement's end after the last.
    const auto current = view_.current();
    if (!current)
        return fail("Locators need an open project.");
    const auto locators = locatorsOf(*current);
    const auto *from = locatorById(locators, id);
    if (from == nullptr)
        return fail("Select a locator to loop from.");
    const auto to = nextLocator(locators, from->pos, true).value_or(arrangementEnd());
    if (to <= from->pos)
        return fail("Nothing follows this locator to loop to.");
    return submitTransport(setLoop(current->transport, true, {from->pos, to}));
}
bool AdiRootComponent::setQuantize(std::int64_t track, bool record, const std::string &choice) {
    const auto current = view_.current();
    const auto *t = current ? current->findTrack(track) : nullptr;
    if (t == nullptr)
        return fail("That track is gone.");
    auto edit = ::adi::ui::setQuantize(*t, record, choice);
    return edit.ops.empty() || submitEdits(std::move(edit.ops));
}
bool AdiRootComponent::setKeepMonitoringLatency(std::int64_t track, bool on) {
    const auto current = view_.current();
    const auto *t = current ? current->findTrack(track) : nullptr;
    if (t == nullptr)
        return fail("That track is gone.");
    if (t->frozen || t->frozenByGroup != 0)
        return false; // The track may have frozen while the monitor menu was open.
    // SC-766: the Track Options button and In/Auto menu share one undo step.
    auto edit = ::adi::ui::setKeepMonitoringLatency(*t, on);
    const auto selected = arrangement.geometry.selectedTracks(reader());
    if (selected.size() > 1 && std::find(selected.begin(), selected.end(), track) != selected.end()) {
        for (const auto id : selected) {
            if (id == track)
                continue;
            const auto *other = current->findTrack(id);
            if (!other || !armable(*other) || other->frozen || other->frozenByGroup != 0)
                continue;
            auto change = ::adi::ui::setKeepMonitoringLatency(*other, on);
            edit.ops.insert(edit.ops.end(), std::make_move_iterator(change.ops.begin()), std::make_move_iterator(change.ops.end()));
        }
    }
    return edit.ops.empty() || submitEdits(std::move(edit.ops));
}
bool AdiRootComponent::toggleSoloInPlace() {
    // From the CURRENT cell (ADR-0201), not the presented frame's, read at pick time: the Options
    // menu and the Solo button's menu (the Mix View's own window too) share the field, and one
    // left open while another threw it still toggles what the project holds now.
    const auto current = view_.current();
    return setSoloInPlace(!(current && current->cue.soloInPlace));
}
bool AdiRootComponent::activateTrack(std::int64_t id, bool withSelection) {
    // From the CURRENT cell (ADR-0201); the batch is one undo step.
    const auto current = view_.current();
    if (!current)
        return fail("Deactivating needs an open project.");
    const auto selected =
        withSelection ? arrangement.geometry.selectedTracks(reader()) : std::vector<std::int64_t>{};
    const auto played = followedLane(*current, "track", id, "mute", timelineTick());
    const auto clickedMuted = played.value ? std::optional<bool>(*played.value >= 0.5) : std::nullopt;
    auto edit = activateTracks(current->tracks, id, selected, clickedMuted);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (!edit.ops.empty() && !submitEdits(std::move(edit.ops)))
        return false;
    // When the desired state already matches the saved mute bit, refresh sees
    // no baseline change; explicitly override any followed mute lane on the acted tracks.
    const bool together =
        selected.size() > 1 && std::find(selected.begin(), selected.end(), id) != selected.end();
    bool ok = true;
    if (overrideLane) {
        for (const auto &k : current->tracks) {
            if (!k || k->kind == "master")
                continue;
            if (!(together ? std::find(selected.begin(), selected.end(), k->id) != selected.end() : k->id == id))
                continue;
            const auto *lane = laneOf(*current, "track", k->id, "mute");
            if (lane && !lane->overridden && !overrideLane(lane->id))
                ok = false;
        }
    }
    return ok;
}
bool AdiRootComponent::insertMeter(std::int64_t pos, const std::string &text) {
    const auto current = view_.current();
    if (!current)
        return fail("Time signatures need an open project.");
    auto edit = ::adi::ui::insertMeter(current->meters, pos, text);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (!submitEdits(std::move(edit.ops)))
        return false;
    arrangement.selectedMeter = pos;
    arrangement.scrub.repaint();
    return true;
}
bool AdiRootComponent::editMeter(std::int64_t pos, const std::string &text) {
    const auto current = view_.current();
    if (!current)
        return fail("Time signatures need an open project.");
    auto edit = ::adi::ui::editMeter(current->meters, pos, text);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (!submitEdits(std::move(edit.ops)))
        return false;
    arrangement.selectedMeter = pos;
    arrangement.scrub.repaint();
    return true;
}
bool AdiRootComponent::moveMeter(std::int64_t from, std::int64_t to) {
    const auto current = view_.current();
    if (!current)
        return fail("Time signatures need an open project.");
    auto edit = ::adi::ui::moveMeter(current->meters, from, to);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (!submitEdits(std::move(edit.ops)))
        return false;
    if (to != from)
        arrangement.selectedMeter = to;
    arrangement.scrub.repaint();
    return true;
}
bool AdiRootComponent::setMeterAtPlay(const std::string &text) {
    const auto current = view_.current();
    if (!current)
        return fail("Time signatures need an open project.");
    const auto at = timelineTick();
    const bool surely = startSurelyStored(current->meters);
    auto edit = setMeterAt(current->meters, at, text, surely);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (edit.ops.empty())
        return true;
    // A 4/4 at the start may be stored or the snapshot's own: insert first, and where the project
    // stores one, replace it.
    if (!surely && edit.ops.size() == 1 && edit.ops.front().payload.at("pos").get<std::int64_t>() == 0)
        return submitStartEdit(std::move(edit.ops), setMeterAt(current->meters, at, text, true).ops);
    return submitEdits(std::move(edit.ops));
}
bool AdiRootComponent::nudgePhase(int direction) {
    const bool ok = setPhaseNudge && setPhaseNudge(direction);
    transport.refresh();
    return ok;
}
bool AdiRootComponent::tapTempo(std::int64_t nowMs) {
    const auto bpm = tap_.tap(nowMs);
    if (!bpm) {
        tapPlayAtMs_.reset();
        const auto current = view_.current();
        tapsToPlay_ = current ? meterAt(timelineTick(), current->meters).numerator : 0;
    }
    if (tapsToPlay_ > 0 && --tapsToPlay_ == 0 && !mailbox_.desiredPlaying() &&
        flag(commands_.settings(), "record.startPlaybackWithTapTempo", false)) {
        const auto tempo = std::clamp(bpm.value_or(this->bpm()), kMinTempo, kMaxTempo);
        tapPlayAtMs_ = nowMs + std::llround(60000. / tempo);
    }
    if (!bpm) {
        tapStep_ = 0;
        tapBpm_ = 0;
        return true;
    }
    const double value = std::round(std::clamp(*bpm, kMinTempo, kMaxTempo) * 100) / 100;
    if (std::abs(value - tapBpm_) < .005)
        return true;
    // The run's step gives way to this tap's, while it is still the latest: one step for the run. A
    // knob edit still held commits first (DF-W29), so the check sees the step that is latest.
    (void)settleHeldEdits();
    if (const auto last = submitter_.nextUndo(); tapStep_ != 0 && last && last->txnId == tapStep_)
        (void)takeBackOwnStep(tapStep_);
    const auto before = submitter_.nextUndo();
    if (!setTempoAtPlay(juce::String(value, 2).toStdString(), "Tap Tempo")) {
        tapPlayAtMs_.reset();
        return false;
    }
    tapBpm_ = value;
    if (const auto after = submitter_.nextUndo(); after && (!before || after->txnId != before->txnId))
        tapStep_ = after->txnId;
    return true;
}
bool AdiRootComponent::setPositionAt(const std::string &text) {
    const auto at = parsePosition(text);
    if (!at)
        return fail("Type a position such as 5.2.3: bar, beat and sixteenth.");
    const auto tick = tickOf(*at, reader().meters());
    if (!tick)
        return fail("Bar " + std::to_string(at->bar) + " has no beat " + std::to_string(at->beat) + ", sixteenth " +
                    std::to_string(at->sixteenth) + " in its time signature.");
    arrangement.placeInsertMarker(*tick);
    return true;
}
bool AdiRootComponent::setTempoChange(std::int64_t pos, const std::string &text) {
    const auto bpm = parseTempo(text);
    if (!bpm) return fail("Type a tempo from 20 to 999 BPM, such as 128 or 97.50.");
    if (pos < 0) return fail("A tempo change cannot precede the start of the song.");
    constexpr auto *label = R"(Change "Song Tempo")";
    CommitOptions options;
    std::vector<OpRequest> ops;
    auto &store = submitter_.store();
    Payload payload{{"pos", pos}, {"bpm", *bpm}, {"curve", 0}};
    // The playback snapshot omits row identity and ramp tension. Preserve both when editing an
    // authored event, and guard the read and replacement against another edit of the project.
    try {
        options.expectHead.emplace(History(store).head());
        SQLite::Statement stmt(store.db(), "SELECT id,bpm,curve,tension FROM tempo_map WHERE pos_ticks=?");
        stmt.bind(1, pos);
        if (stmt.executeStep()) {
            if (stmt.getColumn(1).getDouble() == *bpm) return true;
            payload["id"] = stmt.getColumn(0).getInt64();
            payload["curve"] = stmt.getColumn(2).getInt64();
            payload["tension"] = stmt.getColumn(3).getDouble();
            ops.push_back(track_edits_detail::op("project.removeTempoEvent", {{"pos", pos}}, label));
        }
    } catch (const std::exception &e) {
        return fail(e.what());
    }
    ops.push_back(track_edits_detail::op("project.insertTempoEvent", std::move(payload), label));
    ops.front().selBefore = session_.advisory();
    return edited(submitter_.commitPrepared(ops, [&](Store &target, Actor) {
        return OpJournal(target).commit(ops, options);
    }));
}
bool AdiRootComponent::setTempoAtPlay(const std::string &text, const char *label) {
    const auto current = view_.current();
    if (!current || !current->tempo)
        return fail("The tempo needs an open project.");
    const auto at = timelineTick();
    const auto &events = current->tempo->events;
    const bool surely = tempoSurelyStored(events);
    auto edit = setTempoAt(events, at, text, surely, label);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (edit.ops.empty())
        return true;
    // A 120 at the start may be stored or the snapshot's own, as for the signature.
    if (!surely && edit.ops.size() == 1 && edit.ops.front().payload.at("pos").get<std::int64_t>() == 0)
        return submitStartEdit(std::move(edit.ops), setTempoAt(events, at, text, true, label).ops);
    return submitEdits(std::move(edit.ops));
}
bool AdiRootComponent::submitStartEdit(std::vector<OpRequest> tried, std::vector<OpRequest> otherwise) {
    tried.front().selBefore = session_.advisory();
    if (const auto result = submitter_.submit(std::move(tried)); result.ok)
        return edited(result);
    return submitEdits(std::move(otherwise));
}
bool AdiRootComponent::deleteMeter(std::int64_t pos) {
    const auto current = view_.current();
    if (!current)
        return fail("Time signatures need an open project.");
    auto edit = ::adi::ui::deleteMeter(current->meters, pos);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    if (!submitEdits(std::move(edit.ops)))
        return false;
    arrangement.selectedMeter = -1;
    arrangement.scrub.repaint();
    return true;
}
bool AdiRootComponent::moveTracks(std::int64_t dragged, TrackDrop to) {
    // From the CURRENT cell (ADR-0201); the batch is one undo step, and the selection stays.
    const auto current = view_.current();
    if (!current)
        return fail("Moving tracks needs an open project.");
    auto ids = arrangement.geometry.selectedTracks(reader());
    if (std::find(ids.begin(), ids.end(), dragged) == ids.end())
        ids = {dragged};
    auto edit = ::adi::ui::moveTracks(current->tracks, ids, to);
    if (!edit.refusal.empty())
        return fail(std::move(edit.refusal));
    return submitRoutingEdits(std::move(edit.ops));
}
bool AdiRootComponent::nudgeSelectedTracks(bool down) {
    const auto current = view_.current();
    if (!current)
        return fail("Moving tracks needs an open project.");
    auto ids = arrangement.geometry.selectedTracks(reader());
    auto edit = ::adi::ui::nudgeTracks(current->tracks, ids, down);
    if (edit.ops.empty())
        return true;
    if (!submitEdits(std::move(edit.ops)))
        return false;

    auto &selection = arrangement.geometry.selection;
    if (selection.toTrack != 0) {
        const SnapshotReader updated(view_.current());
        std::vector<TrackRow> rows;
        rowsFromSnapshot(updated, rows);
        ArrangementGeometry check;
        check.selection = selection;
        check.order.build(updated, rows);
        const auto ranged = check.selectedTracks(updated);
        if (!std::is_permutation(ids.begin(), ids.end(), ranged.begin(), ranged.end())) {
            // When a range would reach different tracks after the move, keep the original IDs.
            selection.toTrack = 0;
            std::erase(ids, selection.track);
            selection.picked = std::move(ids);
            publishSelection(SelectionOrigin::Arrangement);
        }
    }
    return true;
}
bool AdiRootComponent::showDeviceView() { return state_.docked || command(AppCommands::ToggleDeviceView); }
bool AdiRootComponent::showClipView() { return state_.clipView || command(AppCommands::ToggleClipView); }
bool AdiRootComponent::setDetailViews(bool showClip, bool showDevices) {
    const bool previousClip = std::exchange(state_.clipView, showClip);
    const bool previousDevices = std::exchange(state_.docked, showDevices);
    if (!persist()) {
        state_.clipView = previousClip;
        state_.docked = previousDevices;
        return fail(error_);
    }
    if ((previousClip || previousDevices) && !showClip && !showDevices) {
        restoreClip_ = previousClip;
        restoreDevices_ = previousDevices;
    }
    if (afterEdit)
        afterEdit();
    error_.clear();
    resized();
    return true;
}
bool AdiRootComponent::toggleDetailRow() {
    if (state_.clipView || state_.docked)
        return setDetailViews(false, false);
    return setDetailViews(restoreClip_, restoreDevices_);
}
bool AdiRootComponent::fullScreen() const {
    const auto *window = dynamic_cast<const juce::ResizableWindow *>(getTopLevelComponent());
    return window != nullptr && window->isFullScreen();
}
bool AdiRootComponent::focusView(int id) {
    // Live's Navigate menu (§41.4.1): the keyboard focus moves to a view, shown first if it
    // was hidden.
    if (state_.mixView && !state_.mixViewDetached &&
        (id == AppCommands::FocusArrangement || id == AppCommands::FocusClipView ||
         id == AppCommands::FocusClipPanels || id == AppCommands::FocusDeviceView ||
         id == AppCommands::FocusMixer)) {
        if (!setMixView(false, false))
            return false;
    }
    switch (id) {
    case AppCommands::FocusControlBar:
        transport.focus();
        return true;
    case AppCommands::FocusArrangement:
        focusIfShowing(arrangement.canvas);
        return true;
    case AppCommands::FocusClipView:
        // The editor of the clip shown: the Note Editor or the Sample Editor. With no clip, the
        // view itself, empty as it is.
        if (!showClipView())
            return false;
        if (clipView.details() == nullptr)
            clipView.focusPanel();
        else if (clipView.midi())
            focusIfShowing(clipView.envelopesShown() ? static_cast<juce::Component &>(clipView.envelopes)
                                                     : static_cast<juce::Component &>(clipView.notes));
        else if (clipView.envelopesShown())
            focusIfShowing(clipView.audioEnvelopes);
        else
            focusIfShowing(clipView.sample);
        return true;
    case AppCommands::FocusClipPanels:
        if (!showClipView())
            return false;
        clipView.foldPanels(false);
        clipView.focusPanel();
        return true;
    case AppCommands::FocusDeviceView:
        if (!state_.docked && !command(AppCommands::ToggleDeviceView))
            return false;
        if (devices.panels.empty())
            return fail("The selected track has no devices.");
        focusIfShowing(*devices.panels.front());
        return true;
    case AppCommands::FocusBrowser:
    case AppCommands::SearchBrowser:
        if (state_.mixView && !state_.mixViewDetached)
            return mixViewPanel.focusChannelSearch();
        if (state_.panels.find(Panel::Browser)->collapsed && !command(AppCommands::ToggleBrowser))
            return false;
        if (id == AppCommands::FocusBrowser) {
            focusIfShowing(browser);
            return true;
        }
        // Ctrl/Cmd+F always searches All, with the library search text ready to type over.
        browser.searchAll();
        focusIfShowing(browser.search);
        browser.search.selectAll();
        return true;
    case AppCommands::FocusMixer: {
        // The Mixer View when it is open, else the track controls, shown first if hidden.
        if (!state_.mixerView && state_.panels.find(Panel::Mixer)->collapsed &&
            !command(AppCommands::ToggleMixer))
            return false;
        auto &panel = state_.mixerView ? mixerView : mixer;
        panel.frame(true);
        return panel.focusTrack(arrangement.geometry.selection.track) ||
               fail("The mixer shows no track.");
    }
    default:
        return false;
    }
}
juce::File AdiRootComponent::writeKeyboardReference() const {
    // Every command, in the order the menus know them, with the keys it has now (a user's own included).
    auto *mappings = commands_.manager.getKeyMappings();
    const auto escape = [](const juce::String &text) {
        return text.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace("\"", "&quot;");
    };
    juce::String html = "<!doctype html><meta charset=\"utf-8\"><title>ADI Keyboard Shortcuts</title>"
                        "<h1>ADI Keyboard Shortcuts</h1><table>";
    for (int id = AppCommands::PlayStop; id <= AppCommands::LastId; ++id) {
        juce::ApplicationCommandInfo info(id);
        commands_.getCommandInfo(id, info);
        juce::StringArray keys;
        if (mappings != nullptr)
            for (const auto &k : mappings->getKeyPressesAssignedToCommand(id))
                keys.add(k.getTextDescriptionWithIcons());
        html << "<tr><td>" << escape(info.shortName) << "</td><td>" << escape(keys.joinIntoString(", "))
             << "</td></tr>";
    }
    html << "</table>";
    const auto file = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ADI Keyboard Shortcuts.html");
    return file.replaceWithText(html, false, false, "\n") ? file : juce::File();
}
void AdiRootComponent::showUndoHistory() {
    undoHistory.refresh();
    undoHistory.setVisible(true);
    undoHistory.toFront(false);
    focusIfShowing(undoHistory.list);
}
bool AdiRootComponent::command(int id) {
    if (!isEnabled() || blocksSongClipboard(*this, id))
        return false;
    if (newerProjectEdit(*this, id))
        return fail(kNewerProjectReason);
    // SC-243: menu and remapped Delete bypass the tool controls' own reset keys.
    if (id == AppCommands::DeleteTrack && (midiToolsFocused(clipView) || toolWindowFocused(*this) || textInputFocused(*this)))
        return false;
    if (id == AppCommands::DeleteTrack && grooves.isShowing() && grooves.hasKeyboardFocus(true))
        return grooves.removeSelected();
    if ((mixViewPanel.stack.hasToolbarFocus() || mixViewPanel.hasAnalyzerControlFocus() ||
         mixViewPanel.hasChannelControlFocus() || mixViewPanel.hasFocusPageControlFocus()) && deviceOrTrackEditCommand(id))
        return false;
    // Publish the same note edit the editor shows before playback or a file operation reads it.
    const bool starting = id == AppCommands::PlaySelection ||
                          ((id == AppCommands::PlayStop || id == AppCommands::ContinuePlay) && !mailbox_.desiredPlaying());
    const bool saving = id == AppCommands::TakeSnapshot || id == AppCommands::SaveAs ||
                        id == AppCommands::SaveCopy || id == AppCommands::CollectAllAndSave || id == AppCommands::CollectAndExport;
    if ((starting || saving) && !clipView.finishTool())
        return false;
    // File commands can read or replace the Set before the Info Text editor loses focus.
    const bool leaving = id == AppCommands::NewProject || id == AppCommands::OpenProject ||
                         id == AppCommands::OpenBackup || id == AppCommands::Quit;
    if ((saving || leaving || id == AppCommands::SaveTemplate || id == AppCommands::SaveDefaultSet) && !commitInfoText())
        return false;
    if (id == AppCommands::Undo || id == AppCommands::Redo) {
        if (recordingHoldsHistory())
            return fail(kRecordingHistoryMessage);
        if (!commitInfoText())
            return false;
        // Undo the uncommitted preview without touching the preceding step or the redo chain.
        if (clipView.hasMarkerDrag()) {
            if (id == AppCommands::Redo) return false;
            return clipView.cancelMarkerDrag();
        }
        if (clipView.hasToolPreview()) {
            if (id == AppCommands::Redo) return false;
            clipView.cancelTool();
            return true;
        }
        mixViewPanel.stack.cancelInteractions();
        devices.cancelDrags();
        transport.cancelDrags();
        grooves.cancelDrags();
        mixer.cancelDrags();
        mixerView.cancelDrags();
        arrangement.cancelDrags();
        clipView.cancelDrags();
    }
    if (mixViewPanel.stack.hasDeviceContext()) {
        if (id == AppCommands::Cut || id == AppCommands::Copy || id == AppCommands::Paste ||
            id == AppCommands::Duplicate || id == AppCommands::RenameTrack || id == AppCommands::DeleteTrack)
            return mixViewPanel.stack.deviceCommand(id);
    }
    // SC-681: while the Browser or the Undo History has the keyboard, Edit > Delete from the menu
    // never acts on the song's selection. In the Browser it removes the chosen tuning (SC-241).
    if (id == AppCommands::DeleteTrack && browser.isShowing() && browser.hasKeyboardFocus(true))
        return browser.removeSelectedTuning();
    if (id == AppCommands::DeleteTrack && undoHistory.isShowing() && undoHistory.hasKeyboardFocus(true))
        return false;
    // The Note Editor, while it has the keyboard, takes the Edit and Options menus' commands for
    // its notes and its own grid (manual 10.5 and on): chosen from a menu, they act where their
    // keys do. Cut, Copy and Paste Time are not the editor's: there they do nothing.
    if (noteEditorHasContext()) {
        if (const int item = noteEditorItem(id, clipView.notes); item != 0)
            return clipView.notes.chooseContextItem(item);
        if (id >= AppCommands::NarrowGrid && id <= AppCommands::FixedGrid) {
            clipView.notes.gridKey(id - AppCommands::NarrowGrid + 1);
            return true;
        }
        if (id == AppCommands::CutTime || id == AppCommands::CopyTime || id == AppCommands::PasteTime)
            return false;
        if (id == AppCommands::RenameTrack)
            return clipView.chooseTitleItem(1);
    }
    if (state_.clipView && clipView.audio() && clipView.sample.hasKeyboardFocus(true)) {
        if (id == AppCommands::PlayStop && !mailbox_.desiredPlaying() && clipView.sample.insert()) {
            clipView.sample.playFromInsert();
            return true;
        }
        if (id == AppCommands::DeleteTrack)
            return clipView.sample.deleteWarpMarker();
        if (clipView.sample.command(id))
            return true;
        if (id == AppCommands::Quantize)
            return fail("Warp the audio clip before quantizing it.");
    }
    if (state_.clipView && clipView.audio() && clipView.envelopesShown() &&
        clipView.audioEnvelopes.hasKeyboardFocus(true) && id == AppCommands::DeleteTrack)
        return clipView.audioEnvelopes.deleteSelectedBreakpoint();
    if (state_.clipView && clipView.midi() && clipView.envelopesShown() &&
        clipView.envelopes.hasKeyboardFocus(true) && id == AppCommands::DeleteTrack)
        return clipView.envelopes.deleteSelectedBreakpoint();
    if (id == AppCommands::Quantize)
        return quantizeArrangement(clipView.quantizeSettings());
    if (id == AppCommands::QuantizeSettings) {
        if (!canQuantizeArrangement())
            return fail("Select a MIDI clip or its notes to use Quantize.");
        return clipView.showQuantizeSettings([safe = SafePointer<AdiRootComponent>(this)](QuantizeSettings settings) {
            return safe != nullptr && safe->quantizeArrangement(settings);
        });
    }
    // The editor's switches, from a menu, whenever it is on screen; the Clip View's full height
    // whenever it is open (manual 10.2).
    if (id >= AppCommands::FoldToNotes && id <= AppCommands::HighlightScales) {
        if (!noteEditorShown())
            return false;
        return clipView.notes.chooseContextItem(id == AppCommands::FoldToNotes   ? NoteEditor::kFoldToNotes
                                                : id == AppCommands::FoldToScale ? NoteEditor::kFoldToScale
                                                                                 : NoteEditor::kHighlightScale);
    }
    if (id >= AppCommands::ArrangePanelsAutomatically && id <= AppCommands::ArrangePanelsVertically) {
        if (!clipView.isVisible())
            return false;
        clipView.arrange(static_cast<ClipViewPanel::Panels>(id - AppCommands::ArrangePanelsAutomatically));
        return true;
    }
    if (id == AppCommands::ExpandClipView) {
        if (!clipView.isVisible())
            return false;
        toggleClipViewFull();
        return true;
    }
    if (id == AppCommands::CropClip) {
        const auto targets = arrangementCrops(*this);
        if (targets.empty())
            return false;
        const char *cropLabel = targets.size() > 1 ? "Crop Clip(s)" : "Crop Clip";
        std::vector<clip_edit::AudioCropTarget> audioTargets;
        std::vector<OpRequest> midiOps;
        std::vector<std::int64_t> selectedIds;
        selectedIds.reserve(targets.size());
        for (const auto &target : targets) {
            selectedIds.push_back(target.clip);
            if (target.audio) {
                audioTargets.push_back({target.clip, target.range});
                continue;
            }
            const auto read = engine::readClipDetails(editStore(), target.clip);
            if (!read.clip)
                return fail(read.error);
            const auto &clip = *read.clip;
            const auto window = ClipWindow::of(clip);
            const auto loopLen = clip.loopEnabled ? loopLengthOf(clip) : std::int64_t{0};
            const auto loopEnd = clip.loopStartTicks + loopLen;
            const auto from = target.range ? window.toSource(target.range->first)
                                           : clip.loopEnabled ? clip.loopStartTicks : clip.startMarkerTicks;
            const auto to = target.range ? window.toSource(target.range->second)
                                         : clip.loopEnabled ? loopEnd : endMarkerOf(clip);
            // A selection reaching into a later pass needs the complete
            // loop, including any selected lead-in. Only the start wraps.
            const bool wrapped = target.range && loopLen > 0 && to > loopEnd;
            const auto keepFrom = wrapped ? std::min(from, clip.loopStartTicks) : from;
            const auto keepTo = wrapped ? loopEnd : to;
            const auto newStart = wrapped && from >= clip.loopStartTicks
                                      ? clip.loopStartTicks + (from - clip.loopStartTicks) % loopLen : from;
            if (keepFrom < 0 || newStart < 0 || keepTo <= newStart)
                return fail("Select a valid range inside the clip.");
            auto edit = cropNotes(clip, keepFrom, keepTo, target.range || clip.loopEnabled);
            if (!edit.refusal.empty())
                return fail(std::move(edit.refusal));
            cropEnvelopes(edit, controllers::readLanes(editStore(), clip.id), keepFrom, keepTo);
            if (!edit.refusal.empty())
                return fail(std::move(edit.refusal));
            auto combined = withOverlaps(clip, std::move(edit));
            const auto currentEnd = endMarkerOf(clip);
            const auto addMarker = [&](const char *type, std::int64_t ticks) {
                combined.ops.push_back(note_edits_detail::op(type, {{"id", clip.id}, {"ticks", ticks}}, cropLabel));
            };
            if (newStart >= currentEnd)
                addMarker("clip.setEndMarker", keepTo);
            if (newStart != clip.startMarkerTicks)
                addMarker("clip.setStartMarker", newStart);
            if (newStart < currentEnd && keepTo != currentEnd)
                addMarker("clip.setEndMarker", keepTo);
            if (target.range) {
                if (clip.loopEnabled && !wrapped) {
                    auto loop = setClipLoop(clip, keepFrom, keepTo - keepFrom);
                    if (!loop.refusal.empty())
                        return fail(std::move(loop.refusal));
                    for (auto &request : loop.ops)
                        combined.ops.push_back(std::move(request));
                }
                const auto newLen = target.range->second - target.range->first;
                if (target.range->first != window.pos || newLen != window.length) {
                    combined.ops.push_back(note_edits_detail::op(
                        "clip.resize", {{"id", clip.id}, {"pos", target.range->first}, {"length", newLen}}, cropLabel));
                }
            }
            for (auto &op : combined.ops) {
                op.label = cropLabel;
                midiOps.push_back(std::move(op));
            }
        }
        if (audioTargets.empty())
            return submitEdits(std::move(midiOps));
        if (capturing_ || importing_)
            return fail("Finish reading the current sample first.");
        auto finish = [this, selectedIds = std::move(selectedIds), midiOps = std::move(midiOps),
                             cropLabel](clip_edit::MaterialEdit &material) mutable {
            capturing_ = false;
            if (!material.edit.ok)
                return fail(material.edit.error);
            for (auto &op : midiOps)
                material.edit.requests.push_back(std::move(op));
            for (auto &request : material.edit.requests)
                request.label = cropLabel;
            material.edit.requests.front().selBefore = session_.advisory();
            if (!edited(submitter_.commitPrepared(material.edit.requests, [&](Store &store, Actor actor) {
                    return clip_edit::commitMaterial(store, material, actor);
                })))
                return false;
            if (selectedIds.size() == 1) {
                selectClip(selectedIds.front());
            } else if (!selectedIds.empty()) {
                selectClip(selectedIds.front());
                arrangement.geometry.selection.pickedClips = selectedIds;
                arrangement.changed();
            }
            return true;
        };
        if (captureCrops) {
            std::vector<CropTarget> cropTargets;
            cropTargets.reserve(audioTargets.size());
            for (const auto &audioTarget : audioTargets)
                cropTargets.push_back({audioTarget.clipId, audioTarget.range});
            if (!captureCrops(std::move(cropTargets), std::move(finish)))
                return fail("Finish reading the current sample first.");
            capturing_ = true;
            say("Cropping the sample. Press Esc to cancel.");
            return true;
        }
        if (audioTargets.size() == 1 && captureCrop) {
            if (!captureCrop(audioTargets.front().clipId, audioTargets.front().range, std::move(finish)))
                return fail("Finish reading the current sample first.");
            capturing_ = true;
            say("Cropping the sample. Press Esc to cancel.");
            return true;
        }
        auto material = clip_edit::prepareAudioCrops(editStore(), audioTargets);
        return finish(material);
    }
    // The editor's own Edit commands outside it: nothing to act on.
    if ((id >= AppCommands::InvertSelection && id < AppCommands::CropClip) || id == AppCommands::FitToTimeRange ||
        (id >= AppCommands::GroupNotesAll && id <= AppCommands::UngroupNotes))
        return false;
    // The application's own: files and Settings.
    // In a window of its own, the Mix View is the application's to open and close (its floating
    // host); docked, the root's.
    if (id == AppCommands::DetachMixView || (id == AppCommands::ToggleMixView && state_.mixViewDetached))
        return applicationCommand && applicationCommand(id);
    if ((id >= AppCommands::NewProject && id <= AppCommands::Settings) || id == AppCommands::Quit ||
        (id >= AppCommands::SaveCopy && id <= AppCommands::CollectAndExport) || id == AppCommands::About ||
        id == AppCommands::SaveDefaultSet || id == AppCommands::SaveTemplate ||
        id == AppCommands::AudioEngine || id == AppCommands::ManageProjectFiles || id == AppCommands::OpenBackup)
        return applicationCommand && applicationCommand(id);
    if ((id >= AppCommands::TimeZoomIn && id <= AppCommands::GoStart) ||
        (id >= AppCommands::InsertMarkerToPlayhead && id <= AppCommands::ShrinkTracks) ||
        (id >= AppCommands::NarrowGrid && id <= AppCommands::FixedGrid))
        return arrangement.command(id);
    // F1…F8: the first eight numbered tracks, in the arrangement's order (returns and Main have letters
    // or none), each alone.
    if (id >= AppCommands::ActivateTrack1 && id <= AppCommands::ActivateTrack8) {
        auto n = id - AppCommands::ActivateTrack1;
        for (const auto row : arrangement.geometry.rows(reader()))
            if (row.track->kind != "return" && row.track->kind != "master" && n-- == 0)
                return activateTrack(row.track->id, false);
        return fail("There is no track " + std::to_string(id - AppCommands::ActivateTrack1 + 1) + ".");
    }
    if (id == AppCommands::AutoZoom) {
        const bool done = arrangement.command(id);
        namesBar.autoZoom.setToggleState(state_.autoZoom, juce::dontSendNotification);
        return done;
    }
    // The docked Mix View covers the Arrangement. Returning may already reveal the requested
    // pane, in which case the ordinary toggle below would immediately hide it again.
    if (state_.mixView && !state_.mixViewDetached) {
        const juce::Component *pane = nullptr;
        switch (id) {
        case AppCommands::ToggleBrowser: pane = &browser; break;
        case AppCommands::ToggleGroovePool:
            if (!grooves.available)
                return false;
            pane = &grooves;
            break;
        case AppCommands::ToggleOverview: pane = &arrangement.overview; break;
        case AppCommands::ToggleMixer: pane = &mixer; break;
        case AppCommands::ToggleMixerView: pane = &mixerView; break;
        case AppCommands::ToggleClipView: pane = &clipView; break;
        case AppCommands::ToggleDeviceView: pane = &devices; break;
        default: break;
        }
        if (pane != nullptr || id == AppCommands::ToggleInfoView) {
            if (!setMixView(false, false))
                return false;
            if (pane != nullptr ? pane->isVisible() : !infoArea_.isEmpty())
                return true;
        }
    }
    // No action carries the presented frame into an edit: OpSubmitter resolves
    // current store/history state on arrival, even when this window is a frame behind.
    bool recordStartRefused = false;
    switch (id) {
    case AppCommands::PlaySelection: {
        const auto range = playbackSelection();
        if (!range)
            return fail("Select a clip or a range of time first.");
        if (isRecording())
            return fail("Stop recording before playing the selection.");
        if (audioPlaybackUnavailable)
            if (const auto why = audioPlaybackUnavailable(); !why.empty())
                return fail(why);
        if (mailbox_.playbackBlocked())
            return fail("Wait for the background render before starting playback.");
        if (!mailbox_.hasRoom())
            return fail("Transport command queue is full");
        OpRequest request;
        request.opType = "transport.play";
        request.payload = Payload::object();
        const auto result = submitter_.submit(std::move(request));
        if (!result)
            return fail(result.error);
        if (!mailbox_.post(TransportMailbox::Command::PlaySelection, range->first, range->second))
            return fail("The transport could not start selection playback.");
        ++recordingStartIntent_;
        setRecordPending(false);
        setRecordingPermissionPending(false);
        break;
    }
    case AppCommands::PlayStop:
    case AppCommands::Stop:
    case AppCommands::ContinuePlay: {
        tapsToPlay_ = 0;
        tapPlayAtMs_.reset();
        // Space starts at the selection's left edge or at the insert marker. Shift+Space continues from the stop point.
        const bool wasPlaying = mailbox_.desiredPlaying();
        const bool rewind = id == AppCommands::Stop && !wasPlaying;
        const bool play = id != AppCommands::Stop && !wasPlaying;
        const bool fromMarker = play && id == AppCommands::PlayStop;
        if (play && audioPlaybackUnavailable)
            if (const auto why = audioPlaybackUnavailable(); !why.empty())
                return fail(why);
        if (play && mailbox_.playbackBlocked())
            return fail("Wait for the background render before starting playback.");
        // Stop clears a waiting request even if the driver cannot accept another command.
        if (!play) {
            ++recordingStartIntent_;
            setRecordPending(false);
            setRecordingPermissionPending(false);
            if (isRecording() && stopRecording)
                stopRecording();
        }
        if (fromMarker && recordPending_) {
            // The Record command starts where Play would, with the saved Count-In.
            if (requestArrangementRecording(playStartTick(), false))
                break;
            if (recordingPermissionPending_)
                return true;
            recordStartRefused = true;
            setRecordPending(false);
        }
        if (!mailbox_.hasRoom(fromMarker ? 2 : 1))
            return fail("Transport command queue is full");
        const bool continuingRecording = play && recordPending_;
        const bool inputReady = !continuingRecording || prepareArrangementRecording([](AdiRootComponent &owner) {
            (void)owner.command(AppCommands::ContinuePlay);
        });
        if (continuingRecording && recordingPermissionPending_)
            return true;
        OpRequest request;
        request.opType = play ? "transport.play" : "transport.stop";
        request.payload = Payload::object();
        const auto result = submitter_.submit(std::move(request));
        if (!result)
            return fail(result.error);
        // Continue keeps the exact stopped sample owned by the driver's mailbox.
        if (continuingRecording) {
            const auto current = view_.current();
            const double rate = mailbox_.sampleRate() > 0 ? mailbox_.sampleRate() : reader().sampleRate();
            const auto resume = current && current->tempo ? mailbox_.continueTick(*current->tempo, rate) : timelineTick();
            if (!inputReady || !beginArrangementRecording(resume, true)) {
                recordStartRefused = true;
                setRecordPending(false);
            }
        }
        if (fromMarker)
            locate(playStartTick());
        using Command = TransportMailbox::Command;
        if (!mailbox_.post(!play ? Command::Stop : fromMarker ? Command::Play : Command::Continue))
            return fail("The transport could not accept the command.");
        if (rewind)
            arrangement.showInsertMarkerAt(0);
        break;
    }
    case AppCommands::ArrangementRecord:
    case AppCommands::ArrangementRecordAlternate:
        if (!toggleRecord(id == AppCommands::ArrangementRecordAlternate))
            return false;
        break;
    case AppCommands::AutomationMode:
        setAutomationMode(!automationMode_);
        return true;
    case AppCommands::LockEnvelopes: {
        std::string why;
        const bool saved = commands_.setEnvelopesLocked(!commands_.envelopesLocked(), why);
        namesBar.lock.setToggleState(commands_.envelopesLocked(), juce::dontSendNotification);
        if (!saved)
            return fail(why.empty() ? "Lock Envelopes could not be saved." : why);
        say({});
        return true;
    }
    case AppCommands::DeleteAutomation: {
        if (!canDeleteShownAutomation())
            return false;
        const auto target = arrangement.canvas.automationCommandTarget();
        return target && deleteAutomationLanes(matchingAutomation(*view_.current(), target->ownerKind,
                                                                  target->ownerId, target->paramRef),
                                               "Delete Automation");
    }
    case AppCommands::DrawMode:
        clipView.notes.setDrawMode(!drawMode());
        return true;
    case AppCommands::ComputerMidiKeyboard:
        computerMidiEnabled_ = !computerMidiEnabled_;
        if (!computerMidiEnabled_)
            releaseComputerMidiKeys();
        transport.keyboard.setToggleState(computerMidiEnabled_, juce::dontSendNotification);
        commands_.manager.commandStatusChanged();
        mark(DirtySet::Transport);
        return true;
    case AppCommands::HelpManual:
    case AppCommands::KeyboardReference: {
        const auto target = id == AppCommands::HelpManual ? juce::URL(kManualAddress)
                                                          : juce::URL(writeKeyboardReference());
        if (target.isEmpty())
            return fail("The keyboard reference could not be written.");
        if (!(openHelp ? openHelp(target) : target.launchInDefaultBrowser()))
            return fail("The system could not open it.");
        break;
    }
    case AppCommands::ImportMidiFile:
    case AppCommands::ExportMidiClip:
        if (id == AppCommands::ExportMidiClip && midiClipForExport() == 0)
            return fail("Select one MIDI clip to export.");
        return applicationCommand && applicationCommand(id);
    case AppCommands::ExportAudio:
        if (!exportAudio)
            return fail("Export runs in the application.");
        exportAudio(exportDefaults());
        break;
    case AppCommands::Undo:
    case AppCommands::Redo: {
        // A knob's last edit, still held for its quiet interval, is the step the user sees last: it
        // commits first, so Undo takes it back and nothing commits on top of a Redo (DF-W29).
        bool empty = false;
        if (!settleHeldEdits(&empty))
            return false;
        // Turned away and back to where it was, it left no step: the edit before it is not this Undo's to take.
        if (empty && id == AppCommands::Undo) {
            commands_.manager.commandStatusChanged();
            return true;
        }
        const auto beforeUndo = id == AppCommands::Undo && automationMode() ? current() : nullptr;
        const auto result = id == AppCommands::Undo ? submitter_.undo() : submitter_.redo();
        if (result.sessionReloadRequired && restoreStoredHistory) {
            const bool undo = id == AppCommands::Undo;
            const auto step = undo ? submitter_.nextUndo() : submitter_.nextRedo();
            const auto direction = undo ? HistoryDirection::Undo : HistoryDirection::Redo;
            if (step && restoreStoredHistory(HistoryStepTarget{direction, step->txnId}))
                return true;
        }
        if (!result.ok)
            return fail(result.error);
        commands_.manager.commandStatusChanged();
        arrangement.followPaused = true;
        if (beforeUndo)
            arrangement.canvas.pulseAutomationUndo(*beforeUndo);
        // Undo puts back what was selected before the undone step (ADR-0021).
        if (id == AppCommands::Undo && result.selBefore) {
            const auto priorTrack = session_.selection().track;
            session_.restore(*result.selBefore);
            if (priorTrack != session_.selection().track)
                refreshSelectionArming();
        }
        reconcileSelection(true);
        break;
    }
    case AppCommands::SwapPanels: {
        const auto previous = state_.panels;
        if (auto refusal = state_.panels.swapSides(getWidth()))
            return fail(refusal.message);
        if (!persist()) {
            state_.panels = previous;
            return fail(error_);
        }
        break;
    }
    case AppCommands::ExtractGroove:
        return grooves.extract(arrangement.geometry.selection.clip);
    case AppCommands::ToggleGroovePool:
        if (!grooves.available) return false;
        if (browserArea_.isEmpty()) {
            if (!toggle(Panel::Browser)) return false;
            grooves.open = true;
        } else grooves.open = !grooves.open;
        resized();
        break;
    case AppCommands::ToggleBrowser:
    case AppCommands::ToggleMixer:
        if (!toggle(id == AppCommands::ToggleBrowser ? Panel::Browser : Panel::Mixer))
            return false;
        break;
    case AppCommands::ToggleMixerView:
        state_.mixerView = !state_.mixerView;
        if (!persist()) {
            state_.mixerView = !state_.mixerView;
            return fail(error_);
        }
        break;
    case AppCommands::ShowChannelEq: {
        // ADR-0204 d1's one window is the Mix View's STACK (ADR-0209 d11): opened there, wherever
        // it opens, on the selected track's row.
        if (!state_.mixView) {
            if (state_.mixViewDetached ? !(applicationCommand && applicationCommand(AppCommands::ToggleMixView))
                                       : !setMixView(true, false))
                return false;
        }
        if (!chooseMixViewTab(static_cast<int>(MixViewPanel::Tab::Stack)))
            return false;
        // SC-359: reveal the channel's own EQ. A channel without one still opens on
        // its row, without adding a processor or changing the song.
        const auto track = arrangement.geometry.selection.track;
        std::int64_t eqDevice = 0;
        if (const auto feed = devices.publication ? devices.publication() : nullptr)
            for (const auto &entry : *feed) {
                if (entry.track != track || entry.plugin)
                    continue;
                if (const auto *function = mix::functionForUid(entry.uid); function && function->kind == mix::Function::Eq) {
                    eqDevice = entry.id;
                    if (devices.folded(eqDevice))
                        devices.fold(eqDevice);
                    break;
                }
            }
        mixViewPanel.frame(reader());
        mixViewPanel.stack.focus(track, eqDevice);
        break;
    }
    case AppCommands::ToggleReferenceTrack:
        if (referenceTrack(SnapshotReader(view_.current())) == 0)
            return fail(kNoReferenceTrack);
        state_.showReference = !state_.showReference;
        if (!persist()) {
            state_.showReference = !state_.showReference;
            return fail(error_);
        }
        arrangement.applyView();
        arrangement.firstShownIfHidden();
        break;
    case AppCommands::PlayReference:
        return fail(referenceTrack(SnapshotReader(view_.current())) == 0 ? kNoReferenceTrack : kReferencePlaybackUnavailable);
    case AppCommands::ToggleMixView:
        return setMixView(!state_.mixView, state_.mixViewDetached);
    case AppCommands::ToggleClipView:
        return setDetailViews(!state_.clipView, state_.docked);
    case AppCommands::ToggleDeviceView:
        return setDetailViews(state_.clipView, !state_.docked);
    case AppCommands::SwitchDetailView: {
        if (!arrangement.isVisible())
            return false;
        const bool showClip = !state_.clipView || (state_.docked && devices.hasKeyboardFocus(true));
        return setDetailViews(showClip, !showClip);
    }
    case AppCommands::Follow:
        state_.follow = !state_.follow;
        if (!persist()) {
            state_.follow = !state_.follow;
            return fail(error_);
        }
        arrangement.followPaused = false;
        break;
    case AppCommands::ToggleOverview:
    case AppCommands::ToggleInOut:
    case AppCommands::ToggleTrackMixer:
    case AppCommands::ToggleMixerInOut:
    case AppCommands::ToggleMixerSends:
    case AppCommands::ToggleTrackOptions:
    case AppCommands::TogglePerformanceImpact:
    case AppCommands::ToggleMixerTrackOptions:
    case AppCommands::ToggleSends: {
        const bool mixerWasOpen = state_.mixerView;
        if (id == AppCommands::ToggleMixerSends || id == AppCommands::ToggleSends || id == AppCommands::TogglePerformanceImpact)
            state_.mixerView = true;
        auto &shown = id == AppCommands::ToggleOverview  ? state_.overview
                      : id == AppCommands::ToggleInOut   ? state_.inOut
                      : id == AppCommands::ToggleSends   ? state_.mixerSends
                      : id == AppCommands::ToggleTrackMixer ? state_.trackMixer
                      : id == AppCommands::ToggleMixerSends ? state_.mixerSends
                      : id == AppCommands::ToggleTrackOptions ? state_.trackOptions
                      : id == AppCommands::ToggleMixerTrackOptions ? state_.mixerTrackOptions
                      : id == AppCommands::TogglePerformanceImpact ? state_.performanceImpact
                                                         : state_.mixerInOut;
        shown = !shown;
        if (!persist()) {
            shown = !shown;
            state_.mixerView = mixerWasOpen;
            return fail(error_);
        }
        // The lanes, and the track controls' rows level with them, move with the Overview;
        // each row, and each Mixer View strip, lays its controls out again with or without In/Out
        // and the sends.
        arrangement.resized();
        for (const auto *panel : {&mixer, &mixerView})
            for (const auto &row : panel->strips()) {
                row->resized();
                row->repaint();
            }
        namesBar.inOut.setToggleState(state_.inOut, juce::dontSendNotification);
        namesBar.sends.setToggleState(state_.mixerSends, juce::dontSendNotification);
        namesBar.delay.setToggleState(state_.trackOptions, juce::dontSendNotification);
        break;
    }
    case AppCommands::FullScreen: {
        // Only a window on the screen can fill it: JUCE reads the monitor's area to do so.
        auto *window = dynamic_cast<juce::ResizableWindow *>(getTopLevelComponent());
        if (window == nullptr || !window->isOnDesktop())
            return fail("This view has no window on the screen to fill it with.");
        window->setFullScreen(!window->isFullScreen());
        break;
    }
    case AppCommands::ToggleInfoView: {
        const bool reopening = state_.panels.find(Panel::Browser)->collapsed;
        if (reopening && !toggle(Panel::Browser))
            return false;
        const bool shown = commands_.infoView();
        const bool showInfo = reopening || !shown;
        if (!showInfo && !commitInfoText())
            return false;
        std::string why;
        if (showInfo != shown && !commands_.setInfoView(showInfo, why)) {
            if (reopening)
                resized();
            return fail(why);
        }
        infoShown_ = commands_.infoView();
        break;
    }
    case AppCommands::ToggleBrowserPreview: {
        const bool enable = !commands_.browserPreviewEnabled();
        std::string why;
        if (!commands_.setBrowserPreviewEnabled(enable, why))
            return fail(why);
        if (!enable && stopSamplePreview)
            stopSamplePreview();
        browser.syncPreviewToggle();
        commands_.manager.commandStatusChanged();
        return true;
    }
    case AppCommands::PreviewSelected:
        return browser.previewSelected();
    case AppCommands::CompareSwitch:
    case AppCommands::CompareCopy:
        return devices.compareFocused(id == AppCommands::CompareSwitch ? DeviceCompare::Switch : DeviceCompare::Copy);
    case AppCommands::HotSwap:
        return devices.hotSwapFocused();
    case AppCommands::BrowserBack:
        return browser.goBack();
    case AppCommands::BrowserForward:
        return browser.goForward();
    case AppCommands::ToggleFavorite:
    case AppCommands::ToggleCollectionRed:
    case AppCommands::ToggleCollectionOrange:
    case AppCommands::ToggleCollectionYellow:
    case AppCommands::ToggleCollectionGreen:
    case AppCommands::ToggleCollectionBlue:
    case AppCommands::ToggleCollectionPurple:
    case AppCommands::ToggleCollectionGray:
        return browser.toggleSelectionMark(static_cast<unsigned>(id - AppCommands::ToggleFavorite));
    case AppCommands::TabMovesFocus: {
        std::string why;
        if (!commands_.setTabMovesFocus(!commands_.tabMovesFocus(), why))
            return fail(why);
        break;
    }
    case AppCommands::DelayCompensation: {
        // Live's switch (manual 18.7): the setting, then the session; no undo step. The strips grey
        // their Track Delay at the next frame.
        // The setting is in force once set, whether or not its file could be written, as the Settings'
        // rows are, so the session follows it either way; a session that refuses keeps its message in
        // the Status Bar (the tail below would clear it), and a file not written is said.
        std::string why;
        const bool saved = commands_.setDelayCompensation(!commands_.delayCompensation(), why);
        if (applyDelayCompensation && !applyDelayCompensation(commands_.delayCompensation()))
            return true;
        if (!saved)
            return fail(why.empty() ? "Delay Compensation could not be changed." : why);
        break;
    }
    case AppCommands::MidiMap:
        return toggleMidiMap();
    case AppCommands::ChaseMidiNotes: {
        // SC-232: Live's switch: the setting, then the session; no undo step.
        std::string why;
        const bool saved = commands_.setChaseMidiNotes(!commands_.chaseMidiNotes(), why);
        if (applyChaseMidiNotes)
            applyChaseMidiNotes(commands_.chaseMidiNotes());
        if (!saved)
            return fail(why.empty() ? "Chase MIDI Notes could not be saved." : why);
        break;
    }
    case AppCommands::SpeakCommands:
    case AppCommands::SpeakLimits:
    case AppCommands::SpeakInfoText:
    case AppCommands::SpeakParameterStates:
    case AppCommands::SpeakExtendedMidiNotes:
    case AppCommands::SpeakSeconds: {
        std::string why;
        if (!commands_.toggleSpeech(id, why)) return fail(why);
        break;
    }
    case AppCommands::WrapTabNavigation: {
        std::string why;
        if (!commands_.setWrapTabNavigation(!commands_.wrapTabNavigation(), why))
            return fail(why);
        break;
    }
    case AppCommands::ShowTakeLanes:
        return arrangement.toggleTakeLanes(arrangement.geometry.selection.track);
    case AppCommands::InsertTakeLane:
        return arrangement.insertTakeLane(arrangement.geometry.selection.track);
    case AppCommands::InsertMidiClip: {
        const auto &sel = arrangement.geometry.selection;
        if (!insertMidiClips(arrangement.geometry.selectedTracks(reader()), std::min(sel.start, sel.end),
                             std::max(sel.start, sel.end)))
            return false;
        break;
    }
    case AppCommands::ImportAudioFile: {
        const auto &selection = arrangement.geometry.selection;
        const auto *track = reader().findTrack(selection.track);
        if (track == nullptr || track->kind != "audio")
            return fail("Select an audio track to import a file.");
        if (track->frozen || track->frozenByGroup != 0)
            return fail(track->frozenByGroup != 0 ? "Unfreeze the group before importing audio."
                                                  : "Unfreeze the track before importing audio.");
        if (importPrompt_)
            return fail("Answer the import prompt first.");
        if (importing_ || capturing_)
            return fail("The last file is still being imported.");
        if (!chooseAudioFile)
            return fail("The audio file chooser is unavailable.");
        const auto root = juce::Component::SafePointer<AdiRootComponent>(this);
        if (!chooseAudioFile([root, id = track->id, tick = selection.insert](const juce::File &file) {
                if (root != nullptr && file != juce::File{})
                    root->dropAudio(file.getFullPathName().toStdString(), id, tick,
                                    file.getFileNameWithoutExtension().toStdString());
            }))
            return fail("Close the open file chooser before importing audio.");
        return true;
    }
    case AppCommands::InsertAudioTrack:
    case AppCommands::InsertMidiTrack:
        return insertTrack(id == AppCommands::InsertMidiTrack);
    case AppCommands::DeleteTrack:
        if (devices.focusedDevice())
            return devices.deleteDevices();
        if (!arrangement.isVisible())
            return false;
        if (arrangement.takeHeaderTarget)
            return arrangement.deleteTakeHeader();
        if (arrangement.takeSelection)
            return false;
        if (arrangement.canvas.hasAutomationSelection() &&
            (arrangement.geometry.selection.start != arrangement.geometry.selection.end ||
             !(arrangement.canvas.hasKeyboardFocus(true) && arrangement.canvas.chosenAutomationPoint())))
            return deleteAutomationRange();
        if (arrangement.selectedLocator != 0)
            return deleteLocator(arrangement.selectedLocator);
        if (arrangement.selectedMeter >= 0)
            return deleteMeter(arrangement.selectedMeter);
        if (arrangement.canvas.hasKeyboardFocus(true) && arrangement.canvas.deleteSelectedHandle())
            return true;
        if (const auto &sel = arrangement.geometry.selection; sel.clip != 0 || sel.start != sel.end)
            return arrangement.canvas.editMaterialSelection(false);
        if (arrangement.canvas.hasKeyboardFocus(true))
            return false;
        return deleteTrack();
    case AppCommands::InsertTimeSignatureChange: {
        // At the insert marker (Live 12 manual 6.5): a field there to type the value; where a marker
        // stands, that marker's value. The start's signature is the control bar's.
        const auto pos = arrangement.geometry.selection.insert;
        const auto current = view_.current();
        if (!current)
            return fail("Time signatures need an open project.");
        if (pos <= 0)
            return fail("The time signature at the start is the control bar's; place the insert marker "
                        "where the change goes.");
        arrangement.selectedMeter = markerAt(current->meters, pos) != 0 ? pos : -1;
        return arrangement.scrub.beginMeterEdit(pos, true);
    }
    case AppCommands::FreezeTrack: {
        const auto *track = reader().findTrack(arrangement.geometry.selection.track);
        return track && renderTrack(track->frozen ? TrackRenderAction::Unfreeze : TrackRenderAction::Freeze, track->id);
    }
    case AppCommands::BounceToNewTrack: {
        const auto range = renderSelection(true);
        return range && renderTrack(TrackRenderAction::BounceToNewTrack, range->tracks.front());
    }
    case AppCommands::ConsolidateMidi: {
        if (const auto range = renderSelection(false)) {
            if (trackRenderDocument_)
                return trackRenderDocument_->consolidateAudio(*range) || fail(trackRenderDocument_->error());
            // A standalone shell owns its store directly, without a document worker.
            auto material = clip_edit::prepareAudioConsolidation(submitter_.store(), *range,
                                                                static_cast<std::uint32_t>(editRate()));
            return edited(submitter_.commitPrepared(material.edit.requests, [&](Store &target, Actor actor) {
                return clip_edit::commitMaterial(target, material, actor);
            }));
        }
        auto prepared = prepareMidiConsolidation();
        if (!commitEdit(std::move(prepared.edit)))
            return false;
        selectClip(prepared.clip);
        return true;
    }
    case AppCommands::GroupTracks:
    case AppCommands::UngroupTracks:
        if (!trackGroupingContext() || !groupTracks(id == AppCommands::UngroupTracks))
            return false;
        break;
    case AppCommands::SelectAll:
        if (!arrangement.selectAll())
            return false;
        if (arrangement.geometry.selection.start == arrangement.geometry.selection.end)
            return true; // A marker alone leaves the current Status Bar message intact.
        break;
    case AppCommands::SoloSelected:
        // With Cue Switches, S cues the track as its Cue button does (MX-08); complete on its own.
        if (const auto current = view_.current(); current && current->cue.cueMode)
            return cueTrack(arrangement.geometry.selection.track);
        if (!soloTrack(arrangement.geometry.selection.track, false))
            return false;
        break;
    case AppCommands::ArmSelected:
        return toggleArm(std::nullopt, false);
    case AppCommands::SoloSwitches:
    case AppCommands::CueSwitches:
        // Complete on its own, as Solo in Place: setCueMode re-reads the session and says why it refuses.
        return setCueMode(id == AppCommands::CueSwitches);
    case AppCommands::SoloInPlace:
        // Complete on its own, as the Solo button's menu is: the session's re-read, the Status Bar
        // and the marks are setSoloInPlace's, so the tail below is not run a second time.
        return toggleSoloInPlace();
    case AppCommands::Cut:
    case AppCommands::Copy:
    case AppCommands::Paste:
    case AppCommands::Duplicate: {
        using Clip = DeviceChainStrip::Clip;
        const auto clip = id == AppCommands::Cut    ? Clip::Cut
                          : id == AppCommands::Copy ? Clip::Copy
                          : id == AppCommands::Paste ? Clip::Paste
                                                     : Clip::Duplicate;
        if (deviceClipboardFirst(clip))
            return devices.clipboard(clip);
        if (clip == Clip::Paste)
            if (const auto track = titleDevicePasteTrack())
                return devices.pasteAt(track, std::nullopt);
        const auto command = id == AppCommands::Cut    ? ClipCommand::Cut
                             : id == AppCommands::Copy ? ClipCommand::Copy
                             : id == AppCommands::Paste ? ClipCommand::Paste
                                                        : ClipCommand::Duplicate;
        if (!arrangement.canvas.hasAutomationSelection() && !canClipClipboard(command) &&
            clip == Clip::Paste && commands_.clipClipboard().empty())
            return fail("Copy a clip, a time selection or a device first.");
        return clipClipboard(command);
    }
    case AppCommands::CreateFade:
        return createFades();
    case AppCommands::DeleteFades:
        return deleteFades();
    case AppCommands::Split:
        return splitAtMarker();
    case AppCommands::ReverseAudio:
        return reverseAudio();
    case AppCommands::ToggleClipVolumeCurve:
        return arrangement.isVisible() && arrangement.canvas.toggleSelectedClipVolumeCurve();
    case AppCommands::CutTime:
    case AppCommands::CopyTime:
    case AppCommands::PasteTime:
    case AppCommands::DuplicateTime:
    case AppCommands::DeleteTime:
    case AppCommands::InsertSilence:
        return timeCommand(id);
    case AppCommands::TogglePluginWindows:
        // Every plug-in window hidden, or shown again where it stood (Auto-Hide still applies).
        pluginWindowsShown_ = !pluginWindowsShown_;
        followPluginWindows(); // shown again as Auto-Hide allows
        commands_.manager.commandStatusChanged();
        return true;
    case AppCommands::UndoHistory:
        if (applicationCommand)
            applicationCommand(AppCommands::UndoHistory);
        else
            showUndoHistory();
        return true;
    case AppCommands::TapTempo:
        return tapTempo(input.ms());
    // The metronome and the loop are complete on their own too (submitTransport).
    case AppCommands::Metronome:
        return toggleMetronome();
    case AppCommands::LoopSelection:
        return loopSelection();
    case AppCommands::SelectLoop:
        return arrangement.selectLoop();
    case AppCommands::PreviousLocator:
    case AppCommands::NextLocator:
        return jumpLocator(id == AppCommands::NextLocator, true);
    case AppCommands::AddLocator:
        return addLocatorAt(timelineTick());
    case AppCommands::DeleteLocator:
        return arrangement.isVisible() && deleteLocator(arrangement.selectedLocator);
    case AppCommands::EditInfoText:
        if (submitter_.store().readOnly())
            return fail("This project is read-only. Use Save As to keep your changes.");
        if (const auto device = devices.focusedDevice())
            return editObjectInfo("device", *device);
        if (!arrangement.isVisible())
            return false;
        if (arrangement.selectedLocator != 0)
            return arrangement.scrub.beginLocatorEdit(arrangement.selectedLocator, true);
        if (const auto clip = arrangement.geometry.selection.clip)
            return editObjectInfo("clip", clip);
        return editObjectInfo("track", arrangement.geometry.selection.track);
    case AppCommands::DeactivateSelected:
        if (!activateTrack(arrangement.geometry.selection.track))
            return false;
        break;
    case AppCommands::InsertReturnTrack:
        if (!insertReturnTrack())
            return false;
        break;
    case AppCommands::ToggleReturnTracks:
        state_.hideReturns = !state_.hideReturns;
        if (!persist()) {
            state_.hideReturns = !state_.hideReturns;
            return fail(error_);
        }
        arrangement.applyView();
        arrangement.firstShownIfHidden();
        namesBar.returns.setToggleState(!state_.hideReturns, juce::dontSendNotification);
        break;
    case AppCommands::RenameTrack:
        // Rename acts on the focused device first, then a selected locator or time signature marker,
        // then the selected clip or track.
        if (devices.isVisible())
            for (auto &panel : devices.panels)
                if (panel->hasKeyboardFocus(true))
                    return panel->beginRename() || fail("Unfold the device to rename it.");
        if (!arrangement.isVisible())
            return false;
        if (arrangement.selectedLocator != 0)
            return arrangement.scrub.beginLocatorEdit(arrangement.selectedLocator, false);
        if (arrangement.selectedMeter >= 0)
            return arrangement.scrub.beginMeterEdit(arrangement.selectedMeter, false);
        // A selected clip is renamed in its title bar, as Live (walk-B B14); a click on a track's
        // header lets the clip go, so Rename then acts on the track.
        if (arrangement.geometry.selection.clip != 0)
            return arrangement.canvas.beginClipRename(arrangement.geometry.selection.clip) ||
                   fail("Scroll the clip into view to rename it.");
        return arrangement.headers.beginRename(arrangement.geometry.selection.track) ||
               fail("Select a track to rename.");
    case AppCommands::FocusControlBar:
    case AppCommands::FocusArrangement:
    case AppCommands::FocusClipView:
    case AppCommands::FocusClipPanels:
    case AppCommands::FocusDeviceView:
    case AppCommands::FocusBrowser:
    case AppCommands::SearchBrowser:
    case AppCommands::FocusMixer:
        return focusView(id) && keyboardMovedFocus();
    case AppCommands::NextNeighbor:
    case AppCommands::PreviousNeighbor:
        // From a mixer switch with the focus, in either mixer; elsewhere nothing moves.
        return (mixerView.focusNeighbour(id == AppCommands::NextNeighbor) ||
                mixer.focusNeighbour(id == AppCommands::NextNeighbor)) &&
               keyboardMovedFocus();
    case AppCommands::ZoomIn:
    case AppCommands::ZoomOut: {
        const auto next = nextZoom(interfaceZoom_, id == AppCommands::ZoomIn);
        if (!next)
            return false;
        interfaceZoom_ = *next;
        if (auto *host = getParentComponent())
            host->resized();
        // Kept for this window on the display it stands on, for the next launch (N4).
        zoomDisplay_ = displayAt(getScreenBounds().getCentre());
        if (std::string why; !commands_.keepZoom(window_, *zoomDisplay_, interfaceZoom_, why)) {
            say("The zoom is not kept for the next launch: " + why);
            return true;
        }
        status.showZoom(interfaceZoom_);
        break;
    }
    default:
        return false;
    }
    if (afterEdit)
        afterEdit();
    if (id == AppCommands::Undo || id == AppCommands::Redo)
        refreshHistoryControls();
    if (!recordStartRefused)
        error_.clear();
    resized();
    return true;
}
namespace {
// Live 12's menu bar (manual §42.28), in Live's order, each menu listing only the commands
// ADI has; 0 is a separator. A menu with none is left out: Help, until there is a Learn
// View (§2.2.1). On the Mac, Settings is the application menu's (§2.3). Transport has no
// menu in Live; Space is its key.
struct MenuEntries {
    const char *name;
    std::vector<int> items;
};
// Live 12's View menu submenus, in a menu's items: Arrangement Track Controls and Mixer Controls.
constexpr int kTrackControlsMenu = -1, kMixerControlsMenu = -2, kOpenRecentMenu = -3, kAccessibilityMenu = -4, kTimeRulerMenu = -5;
constexpr int kFirstRecentProject = 0x4000;
constexpr int kClearRecentProjects = kFirstRecentProject + kRecentProjectLimit;
constexpr int kRemoveUnavailableProjects = kClearRecentProjects + 1;
const std::vector<MenuEntries> &menuBar() {
    using C = AppCommands;
    static const std::vector<MenuEntries> bar{
#if JUCE_MAC
        {"File", {C::NewProject, C::OpenProject, C::OpenBackup, kOpenRecentMenu, 0, C::TakeSnapshot, C::SaveAs, C::SaveCopy, C::CollectAllAndSave,
                  C::CollectAndExport, C::ManageProjectFiles, C::SaveDefaultSet, C::SaveTemplate, 0, C::ExportAudio, C::ExportMidiClip}},
#else
        {"File", {C::NewProject, C::OpenProject, C::OpenBackup, kOpenRecentMenu, 0, C::TakeSnapshot, C::SaveAs, C::SaveCopy, C::CollectAllAndSave,
                  C::CollectAndExport, C::ManageProjectFiles, C::SaveDefaultSet, C::SaveTemplate, 0, C::ExportAudio, C::ExportMidiClip, 0, C::Quit}},
#endif
        // Live's Cut, Copy, Paste and Duplicate, then Delete (§18.2, 41.5); the four act on devices.
        // Loop Selection and Select Loop (manual 6.6, §42.8) after Select All; their place in Live 12's
        // Edit menu is to be read on Live. Split (6.9) heads the clip commands' group, after the
        // clipboard's and the selection's, with Crop Clip (10.7.1) and Consolidate.
        // Invert Selection follows Select All, as measured on Live 12; Quantize and its settings
        // (10.5.8) have a group of their own, with Fit to Time Range (10.5.5); the group's place in
        // Live's menu is to be read on Live.
        {"Edit", {C::Undo, C::Redo, 0, C::Cut, C::Copy, C::Paste, C::Duplicate, C::DeleteTrack, C::DeleteAutomation, 0, C::CutTime, C::CopyTime,
                  C::PasteTime, C::DuplicateTime, C::DeleteTime, C::InsertSilence, 0, C::RenameTrack, C::EditInfoText, C::SelectAll,
                  C::InvertSelection, 0, C::LoopSelection, C::SelectLoop, 0, C::Split, C::CropClip, C::ConsolidateMidi, 0, C::FreezeTrack, C::BounceToNewTrack, 0,
                  C::Quantize, C::QuantizeSettings, C::FitToTimeRange, 0,
                  C::GroupNotesAll, C::GroupNotesOne, C::UngroupNotes, 0,
                  C::GroupTracks, C::UngroupTracks, 0, C::CompareSwitch, C::CompareCopy}},
        // Add Locator and Delete Locator (manual 6.4) after Insert Time Signature Change, then
        // Create Fade In/Out and Delete Fades/Crossfades (6.8); their place in Live 12's Create
        // menu is to be read on Live.
        {"Create", {C::InsertAudioTrack, C::InsertMidiTrack, C::InsertReturnTrack, C::InsertTakeLane, 0,
                    C::InsertMidiClip, C::ImportMidiFile, C::ImportAudioFile, 0,
                    C::InsertTimeSignatureChange, 0,
                    C::AddLocator, C::DeleteLocator, 0, C::CreateFade, C::DeleteFades}},
        // The show and hide toggles in §42.1's order, ADI's Channel EQ after the Mixer. Automation Mode
        // (manual 25.2) after them; its place in Live 12's menu is to be read on Live (PROVISIONAL).
        {"View",
         {C::FullScreen, 0, C::ToggleBrowser, C::ToggleGroovePool, C::ToggleOverview, kTrackControlsMenu, kMixerControlsMenu,
          C::ToggleMixerView, C::ShowChannelEq, C::ToggleMixView, C::DetachMixView, C::ToggleReferenceTrack,
          C::PlayReference, C::ToggleClipView, C::ExpandClipView, C::ToggleDeviceView, C::SwitchDetailView, C::TogglePluginWindows,
          C::ToggleInfoView, C::UndoHistory, 0, C::AutomationMode, 0, C::ZoomIn, C::ZoomOut, 0,
          C::ZoomToSelection, C::ZoomBack, C::OptimizeWidth, C::OptimizeHeight, C::LargeTracks, 0,
          C::ArrangePanelsAutomatically, C::ArrangePanelsHorizontally, C::ArrangePanelsVertically, 0,
          C::FoldToNotes, C::FoldToScale, C::HighlightScales, 0,
          C::SwapPanels}},
        // Follow (§6.2) and the grid's commands (§6.10) are the Options menu's; so is Solo in Place
        // (§18.6), in its own group after the grid's, as Live 12's menu places it (read on Live 12,
        // 5 November: Solo Switches, Cue Switches, Solo in Place, before Settings), and Settings on
        // Windows (§2.3). Solo Switches and Cue Switches are the cue path's (B6, MX-08). Delay
        // Compensation (manual 18.7) stands in its own group before them; its place among Live's
        // other Options entries is to be read on Live 12 (PROVISIONAL). Chase MIDI Notes (SC-232) joins
        // its group, its place among Live's entries to be read too (PROVISIONAL).
#if JUCE_MAC
        {"Options",
         {C::Follow, 0, C::DrawMode, C::ComputerMidiKeyboard, C::MidiMap, C::LockEnvelopes, 0,
          C::NarrowGrid, C::WidenGrid, C::TripletGrid, C::SnapToGrid, C::FixedGrid, kTimeRulerMenu, 0,
          C::DelayCompensation, C::ChaseMidiNotes, 0, C::SoloSwitches, C::CueSwitches, C::SoloInPlace, 0, kAccessibilityMenu}},
#else
        {"Options",
         {C::Follow, 0, C::DrawMode, C::ComputerMidiKeyboard, C::MidiMap, C::LockEnvelopes, 0,
          C::NarrowGrid, C::WidenGrid, C::TripletGrid, C::SnapToGrid, C::FixedGrid, kTimeRulerMenu, 0,
          C::DelayCompensation, C::ChaseMidiNotes, 0, C::SoloSwitches, C::CueSwitches, C::SoloInPlace, 0, kAccessibilityMenu, 0, C::Settings}},
#endif
        // Focus commands follow the views in manual §41.4.1.
        {"Navigate",
         {C::FocusControlBar, C::FocusArrangement, C::FocusClipView, C::FocusDeviceView, C::FocusBrowser, C::FocusClipPanels, 0,
          C::NextNeighbor, C::PreviousNeighbor, 0, C::TabMovesFocus,
          C::WrapTabNavigation}},
        // WIN-09: the manual and the keyboard reference, so the Mac's Cmd+? search finds ADI's menus;
        // the Help View (Learn View) joins it later.
        {"Help", {C::HelpManual, C::KeyboardReference, 0, C::About}}};
    return bar;
}
} // namespace
class ShellMenu final : public juce::MenuBarModel {
  public:
    ShellMenu(AdiRootComponent &r, AppCommands &c) : root(r), commands(c) {
        // AppKit validates key equivalents against the menu's captured enabled flags.
        // Undo can make Redo available before the user opens Edit again.
        setApplicationCommandManagerToWatch(&commands.manager);
    }
    juce::StringArray getMenuBarNames() override {
        juce::StringArray names;
        for (const auto &m : menuBar())
            if (!m.items.empty())
                names.add(m.name);
        return names;
    }
    juce::PopupMenu getMenuForIndex(int, const juce::String &name) override {
        commands.activate(root);
        juce::PopupMenu menu;
        for (const auto &m : menuBar())
            if (name == m.name)
                for (const int id : m.items) {
                    if (id == 0)
                        menu.addSeparator();
                    else if (id == kAccessibilityMenu) {
                        juce::PopupMenu speech;
                        speech.addCommandItem(&commands.manager, AppCommands::SpeakInfoText);
                        speech.addSeparator();
                        for (const int choice : {AppCommands::SpeakCommands, AppCommands::SpeakLimits,
                                                 AppCommands::SpeakSeconds, AppCommands::SpeakParameterStates,
                                                 AppCommands::SpeakExtendedMidiNotes})
                            speech.addCommandItem(&commands.manager, choice);
                        menu.addSubMenu("Accessibility", std::move(speech));
                    }
                    else if (id == kTrackControlsMenu)
                        menu.addSubMenu("Arrangement Track Controls", root.trackControlsMenu());
                    else if (id == kTimeRulerMenu) {
                        juce::PopupMenu formats;
                        const auto snapshot = root.current();
                        const auto selected = snapshot ? snapshot->timeRulerFormat : std::nullopt;
                        int format = 0;
                        for (const auto *label : kTimeRulerFormats) {
                            formats.addItem(label, selected.has_value(), selected.value_or(0) == format,
                                [safe = juce::Component::SafePointer<AdiRootComponent>(&root), format] {
                                    const auto current = safe ? safe->current() : nullptr;
                                    if (current && current->timeRulerFormat && *current->timeRulerFormat != format)
                                        safe->submitEdit("project.setTimeRulerFormat", {{"format", format}},
                                                         "Change Time Ruler Format");
                                });
                            ++format;
                        }
                        menu.addSubMenu("Time Ruler Format", std::move(formats), selected.has_value());
                    }
                    else if (id == kMixerControlsMenu)
                        menu.addSubMenu("Mixer Controls", root.mixerOptionsMenu(true));
                    else if (id == AppCommands::ToggleReferenceTrack || id == AppCommands::PlayReference)
                        root.addReferenceCommand(menu, id);
                    else if (id == kOpenRecentMenu) {
                        auto recent = recentMenu();
                        menu.addSubMenu("Open Recent", std::move(recent), !recentItems_.empty());
                    } else
                        menu.addCommandItem(&commands.manager, id);
                }
        return menu;
    }
    void menuItemSelected(int id, int) override {
        if (id == kClearRecentProjects || id == kRemoveUnavailableProjects) {
            commands.clearRecentProjects(id == kRemoveUnavailableProjects);
            menuItemsChanged();
        } else if (const auto index = static_cast<std::size_t>(id - kFirstRecentProject);
                   index < recentItems_.size() && root.openProjectFile) {
            // Opening a project replaces the root and its menu. Keep a local copy of the action and path.
            auto open = root.openProjectFile;
            const auto file = recentItems_[index];
            if (root.commitInfoText())
                open(file);
        }
    }

  private:
    void applicationCommandInvoked(const juce::ApplicationCommandTarget::InvocationInfo &info) override {
        // Watching state must not make the menu bar flash on every application shortcut.
        auto notification = info;
        notification.commandFlags |= juce::ApplicationCommandInfo::dontTriggerVisualFeedback;
        juce::MenuBarModel::applicationCommandInvoked(notification);
    }
    AdiRootComponent &root;
    AppCommands &commands;
    std::vector<juce::File> recentItems_;

    juce::PopupMenu recentMenu() {
        juce::PopupMenu menu;
        recentItems_.clear();
        const auto &files = commands.recentProjects();
        for (int i = 0; i < files.getNumFiles(); ++i)
            recentItems_.push_back(files.getFile(i));
        bool unavailable = false;
        for (std::size_t i = 0; i < recentItems_.size(); ++i) {
            const auto &file = recentItems_[i];
            auto name = file.getFileNameWithoutExtension();
            if (std::count_if(recentItems_.begin(), recentItems_.end(), [&name](const auto &other) {
                    return other.getFileNameWithoutExtension() == name;
                }) > 1)
                name = file.getFullPathName();
            const bool present = file.existsAsFile();
            menu.addItem(kFirstRecentProject + static_cast<int>(i), name, present);
            unavailable |= !present;
        }
        if (!recentItems_.empty()) {
            menu.addSeparator();
            menu.addItem(kRemoveUnavailableProjects, "Remove Unavailable Projects", unavailable);
            menu.addItem(kClearRecentProjects, "Clear List");
        }
        return menu;
    }
};
juce::PopupMenu applicationMenu(AppCommands &commands) {
    juce::PopupMenu menu;
    menu.addCommandItem(&commands.manager, AppCommands::Settings);
    return menu;
}
int menuForKey(juce::MenuBarModel &bar, const juce::KeyPress &key) {
    if (key.getModifiers().withoutMouseButtons() != juce::ModifierKeys(juce::ModifierKeys::altModifier))
        return -1;
    const auto resolved = nonLatinShortcutFallback(key);
    const auto letter = juce::CharacterFunctions::toLowerCase(static_cast<juce::juce_wchar>(resolved.getKeyCode()));
    const auto names = bar.getMenuBarNames();
    for (int i = 0; i < names.size(); ++i)
        if (juce::CharacterFunctions::toLowerCase(names[i][0]) == letter)
            return i;
    return -1;
}
std::optional<float> nextZoom(float now, bool in) noexcept {
    const int percent = juce::roundToInt(now * 100.f) + (in ? 1 : -1);
    if (percent < 50 || percent > 500)
        return std::nullopt;
    return static_cast<float>(percent) / 100.f;
}
std::string displayId(const juce::Displays::Display &d) {
    const auto a = d.logicalBounds.toNearestInt();
    return std::to_string(a.getX()) + ":" + std::to_string(a.getY()) + ":" + std::to_string(a.getWidth()) + ":" +
           std::to_string(a.getHeight()) + ":" + std::to_string(static_cast<int>(d.dpi));
}
juce::StringArray launchArguments(const juce::String &commandLine) {
    juce::StringArray arguments;
    for (const auto &token : juce::StringArray::fromTokens(commandLine, true))
        if (const auto argument = token.unquoted().trim(); argument.isNotEmpty())
            arguments.add(argument);
    return arguments;
}
bool isTestLaunch(const juce::String &commandLine) {
    for (const auto &t : launchArguments(commandLine))
        if (t == "--smoke-output" || t == "--control-test")
            return true;
    return false;
}
juce::File forwardedLaunch(const juce::String &commandLine, const juce::File &directory,
                           std::initializer_list<juce::Component::SafePointer<juce::Component>> windows) {
    if (isTestLaunch(commandLine))
        return {};
    // Raising one window can dismiss another. Check each safe pointer at use,
    // with the current modal last so it remains above the windows it blocks.
    for (const auto &safe : windows) {
        auto *window = safe.getComponent();
        if (!window)
            continue;
        auto *doc = dynamic_cast<juce::DocumentWindow *>(window);
        if (doc && doc->isMinimised())
            doc->setMinimised(false);
        if (safe && safe->isVisible())
            safe->toFront(true);
    }
    for (const auto &argument : launchArguments(commandLine))
        if (!argument.startsWithChar('-')) {
            const auto file = directory.getChildFile(argument);
            if (file.existsAsFile())
                return file;
            break;
        }
    return {};
}
int windowRenderer(const juce::StringArray &engines, bool accelerated) {
    if (accelerated)
        for (const auto *name : {"Direct2D", "CoreGraphics Renderer"})
            if (const int index = engines.indexOf(name); index >= 0)
                return index;
    return engines.indexOf("Software Renderer");
}
juce::File defaultProjectsFolder(const settings::AppSettings &settings, const juce::File &documents) {
    if (documents != juce::File{})
        return documents.getChildFile("ADI").getChildFile("Projects");
    return juce::File(juce::String::fromUTF8(
                          reinterpret_cast<const char *>(settings.file().parent_path().u8string().c_str())))
        .getChildFile("projects");
}
juce::File projectsFolder(const settings::AppSettings &settings) {
    const auto chosen = settings.get("files.projectsFolder");
    // WTS-01: a launch isolated by ADI_HOME (every test) never reaches the user's documents.
    const auto documents = juce::SystemStats::getEnvironmentVariable("ADI_HOME", {}).isNotEmpty()
                               ? juce::File{}
                               : juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
    auto directory = chosen.is_string() && !chosen.get_ref<const std::string &>().empty()
                         ? juce::File(juce::String::fromUTF8(chosen.get_ref<const std::string &>().c_str()))
                         : defaultProjectsFolder(settings, documents);
    directory.createDirectory();
    return directory;
}
juce::File nextUntitledProject(const settings::AppSettings &settings) {
    const auto parent = projectsFolder(settings);
    for (int index = 1; ; ++index) {
        const auto name = index == 1 ? juce::String("Untitled") : "Untitled(" + juce::String(index) + ")";
        if (parent.getChildFile(name + ".adi").exists())
            continue;
        const auto directory = parent.getChildFile(name);
        const auto path = media::pathFromUtf8(directory.getFullPathName().toStdString());
        std::error_code error;
        if (std::filesystem::create_directory(path, error))
            return directory.getChildFile(name + ".adi");
        if (error && error != std::errc::file_exists)
            return {};
    }
}
std::string untitledFolderProblem(const juce::File &folder, const std::string &detail) {
    const auto where = "“" + folder.getFullPathName().toStdString() + "”";
    std::string why;
    if (!folder.isDirectory())
        why = "ADI could not make its projects folder " + where + ".";
    else if (!folder.hasWriteAccess())
        why = "ADI cannot write to its projects folder " + where + ".";
    else if (folder.getBytesFreeOnVolume() < 1024 * 1024)
        why = "The disk that holds the projects folder " + where + " is full.";
    else
        why = "ADI could not make a new project in " + where + ".";
    if (!detail.empty())
        why += " " + detail;
    return why + "\n\nOpen a project you already have, or choose another folder for new projects.";
}
void finishClosingUntitledProject(const std::filesystem::path &path, const media::FileIdentity &identity,
                                  const std::filesystem::path &privateFolder, bool mayDiscard,
                                  AppCommands *recentProjects) {
    if (mayDiscard && discardUntouchedProject(path, identity)) {
        std::error_code error;
        if (!privateFolder.empty() &&
            std::filesystem::is_directory(std::filesystem::symlink_status(privateFolder, error)))
            (void)std::filesystem::remove(privateFolder, error); // empty directory only
    } else if (recentProjects) {
        const auto file = juce::File(juce::String(media::pathUtf8(path)));
        if (file.existsAsFile())
            recentProjects->rememberProject(file);
    }
}
juce::File songProjectFile(const juce::File &file) {
    const auto name = file.getFileNameWithoutExtension();
    if (name.isEmpty() || name == "." || name == "..")
        return {};
    const auto parent = file.getParentDirectory();
    if (file.existsAsFile() || parent == parent.getSiblingFile(name))
        return file;
    return parent.getChildFile(name).getChildFile(file.getFileName());
}
std::string displayAt(juce::Point<int> screen) {
    const auto *d = juce::Desktop::getInstance().getDisplays().getDisplayForPoint(screen.toFloat());
    return d != nullptr ? displayId(*d) : std::string();
}
void AdiRootComponent::followDisplay() {
    const auto display = displayAt(getScreenBounds().getCentre());
    if (zoomDisplay_ == display)
        return;
    zoomDisplay_ = display;
    const auto kept = commands_.keptZoom(window_, display);
    if (!kept || juce::approximatelyEqual(*kept, interfaceZoom_))
        return;
    interfaceZoom_ = *kept;
    if (auto *host = getParentComponent())
        host->resized();
}
ZoomHost::ZoomHost(std::unique_ptr<AdiRootComponent> root) : root_(std::move(root)) {
    setOpaque(true);
    addAndMakeVisible(*root_);
    setSize(root_->getWidth(), root_->getHeight());
}
void ZoomHost::resized() {
    if (auto *window = findParentComponentOfClass<AdiWindow>())
        window->updateZoomLimits();
    const float z = root_->interfaceZoom();
    root_->setTransform(juce::AffineTransform::scale(z));
    root_->setBounds(0, 0, juce::roundToInt(static_cast<float>(getWidth()) / z),
                     juce::roundToInt(static_cast<float>(getHeight()) / z));
}
AdiWindow::AdiWindow(std::unique_ptr<AdiRootComponent> root, AppCommands &commands,
                     bool onDesktop)
    : DocumentWindow("ADI", look::windowBack, DocumentWindow::allButtons, onDesktop),
      root_(root.get()), commands_(commands), clock_(this, [this](double) {
          followSettings();
          root_->vblankFrame();
      }) {
    setContentOwned(new ZoomHost(std::move(root)), true);
    setResizable(true, false);
    updateZoomLimits();
    addKeyListener(this);
    // Floating tooltips are on by default after 600 ms, a deliberate deviation
    // the director confirmed by name (ADR-0203 d12, ADR-0131); one per window.
    followSettings();
    commands_.activate(*root_);
    menu_ = std::make_unique<ShellMenu>(*root_, commands_);
    // On the Mac the menu is the application's, at the top of the screen, as Live's,
    // with Settings in the application menu.
#if JUCE_MAC
    if (onDesktop) {
        const auto appMenu = applicationMenu(commands_);
        juce::MenuBarModel::setMacMainMenu(menu_.get(), &appMenu);
    }
#else
    setMenuBar(menu_.get());
#endif
}
void AdiWindow::visibilityChanged() {
    if (!quiet)
        DocumentWindow::visibilityChanged();
}
void AdiWindow::activeWindowStatusChanged() {
    DocumentWindow::activeWindowStatusChanged();
    if (root_ != nullptr && !isActiveWindow())
        root_->releaseComputerMidiKeys();
}
void AdiWindow::updateZoomLimits() {
    int width = juce::roundToInt(808.f * root_->interfaceZoom());
    int height = juce::roundToInt(651.5f * root_->interfaceZoom());
    const auto *display = juce::Desktop::getInstance().getDisplays().getDisplayForRect(getScreenBounds());
    const auto area = display ? display->userBounds.toNearestInt() : juce::Rectangle<int>{};
    if (!area.isEmpty()) {
        width = std::min(width, area.getWidth());
        height = std::min(height, area.getHeight());
    }
    const auto *limits = getConstrainer();
    if (limits == nullptr || limits->getMinimumWidth() != width || limits->getMinimumHeight() != height) {
        const bool grows = width > getWidth() || height > getHeight();
        setResizeLimits(width, height, 10000, 10000);
        if (grows && !area.isEmpty())
            setBounds(getBounds().constrainedWithin(area));
    }
}
void AdiWindow::moved() {
    DocumentWindow::moved();
    root_->followDisplay();
    updateZoomLimits();
    place.moved();
}
void AdiWindow::resized() {
    DocumentWindow::resized();
    place.moved();
}
void AdiWindow::parentSizeChanged() {
    DocumentWindow::parentSizeChanged();
    updateZoomLimits();
    if (!isFullScreen() && keepReachable(*this))
        place.moved();
}
void AdiWindow::broughtToFront() {
    DocumentWindow::broughtToFront();
    // The owned windows stay above the main window (WIN-03).
    if (root_->pluginHost != nullptr)
        root_->pluginHost->ownerToFront();
}
void AdiWindow::minimisationStateChanged(bool minimised) {
    // The owned windows go down and come back with it (WIN-03).
    if (root_->pluginHost != nullptr)
        root_->pluginHost->ownerMinimised(minimised);
    root_->infoSpectrum.suspend(minimised);
    root_->devices.suspendParameters(minimised);
    if (root_->mixViewPanel.getParentComponent() == root_) {
        root_->mixViewPanel.suspendAnalysis(minimised);
        root_->mixViewPanel.stack.suspendParameters(minimised || !root_->state().mixView);
        if (minimised) root_->mixViewPanel.stack.cancelInteractions();
    }
    if (minimised) root_->devices.cancelFunctionInteractions();
}
AdiWindow::~AdiWindow() {
#if JUCE_MAC
    if (juce::MenuBarModel::getMacMainMenu() == menu_.get())
        juce::MenuBarModel::setMacMainMenu(nullptr);
#else
    setMenuBar(nullptr);
#endif
    removeKeyListener(this);
}
juce::MenuBarModel *AdiWindow::menu() noexcept { return menu_.get(); }
void AdiWindow::followSettings() { followTooltips(*this, commands_, tips_, tipDelayMs_); }
juce::String windowTooltipLabel(const juce::Component &component) {
    return static_cast<bool>(component.getProperties()[controls::iconTooltip]) ? component.getTitle() : juce::String{};
}
namespace {
class IconTooltipWindow final : public juce::TooltipWindow {
  public:
    using juce::TooltipWindow::TooltipWindow;
  private:
    juce::String getTipFor(juce::Component &component) override {
        const auto label = windowTooltipLabel(component);
        // JUCE still owns foreground, modal and button-down suppression.
        return label.isNotEmpty() && juce::TooltipWindow::getTipFor(component).isNotEmpty() ? label : juce::String{};
    }
};
} // namespace
void followTooltips(juce::Component &window, const AppCommands &commands,
                    std::unique_ptr<juce::TooltipWindow> &tips, int &delayMs) {
    if (!commands.tooltips()) {
        tips.reset();
        return;
    }
    if (tips == nullptr) {
        delayMs = commands.tooltipDelayMs();
        tips = std::make_unique<IconTooltipWindow>(&window, delayMs);
    } else if (delayMs != commands.tooltipDelayMs()) {
        delayMs = commands.tooltipDelayMs();
        tips->setMillisecondsBeforeTipAppears(delayMs);
    }
}
bool AdiWindow::keyPressed(const juce::KeyPress &key, juce::Component *) {
    if (!root_->isEnabled())
        return true;
#if !JUCE_MAC
    // Alt and a menu's first letter opens it (§42.28); JUCE's menus then take the arrows,
    // to move through a menu and on to its neighbours, and Enter.
    if (const int index = menuForKey(*menu_, key); index >= 0) {
        if (auto *bar = dynamic_cast<juce::MenuBarComponent *>(getMenuBarComponent()))
            bar->showMenu(index);
        return true;
    }
#endif
    return commands_.key(key, *root_);
}
bool AdiWindow::keyStateChanged(bool isKeyDown, juce::Component *) {
    // A held key comes up wherever the focus is: the root lets it go.
    return root_->keyStateChanged(isKeyDown);
}
AdiRootComponent::ImportPrompt::ImportPrompt(std::size_t files, const ImportChoices &choices, Reply reply)
    : title_(files == 1 ? juce::String("Import Audio") : "Import " + juce::String(static_cast<int>(files)) + " Audio Files"),
      answer_(std::move(reply)) {
    for (auto *b : {&warp, &fades, &copy, &stopAsking})
        addAndMakeVisible(*b);
    stopAsking.setTooltip("To show this prompt again, restore warnings in Settings > Display & Input.");
    warp.setToggleState(choices.warp, juce::dontSendNotification);
    fades.setToggleState(choices.edgeFades, juce::dontSendNotification);
    copy.setToggleState(choices.copyIn, juce::dontSendNotification);
    // Live's Warp modes, in Live's order (manual 9.2.1); ADI's stretch is its own (ADR-0061).
    int item = 1;
    for (const auto &choice : kWarpModeChoices) {
        mode.addItem(choice.name, item);
        if (choice.mode == choices.mode)
            mode.setSelectedId(item, juce::dontSendNotification);
        ++item;
    }
    mode.setEnabled(choices.warp);
    warp.onClick = [this] { mode.setEnabled(warp.getToggleState()); };
    addAndMakeVisible(mode);
    addAndMakeVisible(import);
    addAndMakeVisible(cancel);
    import.onClick = [this] { this->answer(true); };
    cancel.onClick = [this] { this->answer(false); };
    setWantsKeyboardFocus(true);
}
ImportChoices AdiRootComponent::ImportPrompt::choices() const {
    ImportChoices out;
    out.warp = warp.getToggleState();
    out.edgeFades = fades.getToggleState();
    out.copyIn = copy.getToggleState();
    if (const auto id = mode.getSelectedId(); id >= 1 && id <= static_cast<int>(kWarpModeChoices.size()))
        out.mode = kWarpModeChoices[static_cast<std::size_t>(id - 1)].mode;
    return out;
}
void AdiRootComponent::ImportPrompt::answer(bool importing) {
    if (!answer_)
        return;
    auto reply = std::move(answer_);
    answer_ = nullptr;
    reply(importing ? std::optional<ImportChoices>(choices()) : std::nullopt,
          importing && stopAsking.getToggleState());
}
bool AdiRootComponent::ImportPrompt::keyPressed(const juce::KeyPress &key) {
    if (key == juce::KeyPress::returnKey) {
        answer(true);
        return true;
    }
    if (key == juce::KeyPress::escapeKey) {
        answer(false);
        return true;
    }
    if (key.getKeyCode() == juce::KeyPress::tabKey) {
        // Round its own controls, whatever the window's Tab setting.
        std::array<juce::Component *, 7> order{&warp, &mode, &fades, &copy, &stopAsking, &import, &cancel};
        const auto at = std::find(order.begin(), order.end(), getCurrentlyFocusedComponent());
        const auto step = key.getModifiers().isShiftDown() ? order.size() - 1 : 1;
        const auto from = at == order.end() ? (step == 1 ? order.size() - 1 : 0)
                                            : static_cast<std::size_t>(at - order.begin());
        for (std::size_t n = 1; n <= order.size(); ++n) {
            auto *next = order[(from + n * step) % order.size()];
            if (next->isEnabled()) {
                focusIfShowing(*next);
                break;
            }
        }
        return true;
    }
    return true;
}
void AdiRootComponent::ImportPrompt::paint(juce::Graphics &g) {
    // A title bar above the choices.
    g.setColour(look::panel);
    g.fillRoundedRectangle(getLocalBounds().toFloat(), look::radiusControl);
    g.setColour(look::field);
    g.fillRect(getLocalBounds().withHeight(24).reduced(1, 1));
    g.setColour(look::text);
    g.setFont(look::font(look::fontHeading, true));
    g.drawText(title_, getLocalBounds().withHeight(24).reduced(8, 0), juce::Justification::centredLeft);
    g.setColour(look::separator);
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), look::radiusControl, look::hairline);
}
void AdiRootComponent::ImportPrompt::resized() {
    auto r = getLocalBounds().withTrimmedTop(32).reduced(10, 0);
    auto row = r.removeFromTop(26);
    warp.setBounds(row.removeFromLeft(90));
    mode.setBounds(row.removeFromLeft(150).reduced(0, 2));
    fades.setBounds(r.removeFromTop(26));
    copy.setBounds(r.removeFromTop(26));
    stopAsking.setBounds(r.removeFromTop(26));
    auto foot = getLocalBounds().removeFromBottom(40).reduced(10, 8);
    cancel.setBounds(foot.removeFromRight(80));
    foot.removeFromRight(8);
    import.setBounds(foot.removeFromRight(80));
}
void AdiRootComponent::addReenableAutomation(juce::PopupMenu &menu, const engine::AutomationLaneNode *lane) {
    if (lane == nullptr)
        return;
    if (menu.getNumItems() > 0)
        menu.addSeparator();
    const auto id = lane->id;
    menu.addItem("Re-Enable Automation", lane->overridden, false, [safe = SafePointer<AdiRootComponent>(this), id] {
        if (!safe)
            return;
        if (!safe->reenableLane)
            safe->say("Re-Enable Automation needs the project's session.");
        else
            safe->reenableLane(id); // a refusal says why
    });
}
} // namespace adi::ui
