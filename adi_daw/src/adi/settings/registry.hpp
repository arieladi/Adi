// SPDX-License-Identifier: GPL-3.0-or-later
//
// The settings registry: every setting the Settings window shows, typed.
// ADR-0125 (R-01 to R-07), ADR-0145, ADR-0152. docs/SETTINGS.md is the prose.
//
// One table, read by every page, the Find box (R-02), presets (R-04), bundles
// (R-05) and the agent's pipeline (R-07). A setting that is not here does not
// exist: the store refuses an unknown key from a caller, while keeping one a
// newer build wrote.
//
// Scope (R-03) decides who owns the value:
//   App      this application's settings.json (ADR-0149); the store writes it.
//   Project  a row in the .adi, changed only by an op. The registry names the
//            op and the store refuses to write it -- the file is not ours to
//            touch outside the op log (ADR-0003).
//   Device   a device's own state; listed for the badge, stored by the device.

#pragma once

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace adi::settings {

using Value = nlohmann::json;

/// Table: numbers keyed by text, each within the row's range when it has one
/// (`window.zoom`: a window's interface zoom per display, N4). Record: an object
/// whose shape the row's own `check` validates (`audio.channelConfig`, N20).
enum class Type { Bool, Int, Real, Text, Choice, Path, PathList, Table, Record };
enum class Scope { App, Project, Device };

[[nodiscard]] const char* toString(Type);
[[nodiscard]] const char* toString(Scope);

struct Setting {
    std::string key;        // "audio.bufferSize" -- permanent, like an op name
    Type type = Type::Bool;
    Scope scope = Scope::App;
    std::string page;       // Empty for an internal preference. Otherwise the left-hand
                            // list (R-01): Live's ten tab names for Live's
                            // tabs ("Display & Input" .. "Licenses & Updates"), ADI's own after
    std::string section;    // Live's section within the tab ("Audio Device", "Latency");
                            // empty: the tab's own group. ADI's pages have none.
    std::string label;      // what the page shows
    std::string help;       // what the Find box searches with the label (R-02)
    Value defaultValue;
    std::vector<Value> choices;   // Type::Choice: the allowed values, in order
    double min = 0.0;             // Int, Real and each Table value: inclusive range, when max > min
    double max = 0.0;
    std::string op;         // Project scope: the op that sets it (OPS.md 9)
    /// Type::Record: the shape check, from the record's own header; `why` says what is wrong.
    std::function<bool(const Value&, std::string&)> check;
    /// ADR-0125 d2: on the agent's whitelist. Off unless someone set it on
    /// purpose -- a new setting is never agent-writable by default.
    bool agentMayChange = false;
};

/// ADR-0157's ladder, the only rates a sample-rate chooser offers: 44.1 / 48,
/// 88.2 / 96, 176.4 / 192, 352.8 / 384 and 705.6 / 768 kHz. Nothing lower.
[[nodiscard]] std::vector<Value> sampleRateLadder();

inline constexpr char kGraphWorkersKey[] = "audio.graphWorkers";
inline constexpr int kGraphWorkersMinimumFrames = 1024;
/// Resolve the internal DEV-23 preference using the granted device buffer.
/// Unknown and nonpositive buffer sizes keep the serial path.
[[nodiscard]] bool graphWorkersEnabled(const Value& setting, int grantedFrames) noexcept;

inline constexpr char kNewMidiInputTrackKey[] = "midi.trackOnForNewInputs";
inline constexpr char kEmptyArrangementTrackKey[] = "editing.emptyArrangementTrack";
inline constexpr char kBrowserFavoriteMarksKey[] = "browser.favoriteMarks";
inline constexpr char kBrowserLabelsKey[] = "browser.labels";
inline constexpr char kBrowserPreviewEnabledKey[] = "browser.previewEnabled";
inline constexpr bool kBrowserPreviewStartsEnabled = false;
/// SC-145: the width of the Browser's left list, kept with the program as Live keeps its Browser.
inline constexpr char kBrowserSidebarWidthKey[] = "browser.sidebarWidth";
inline constexpr int kBrowserSidebarWidthDefault = 113, kBrowserSidebarWidthMin = 60, kBrowserSidebarWidthMax = 2000;
/// SC-138: the Browser list's columns beside Name ("date", "size", "kind", comma-separated) and
/// whether its file names show their extension, both chosen from the list header's menu.
inline constexpr char kBrowserColumnsKey[] = "browser.columns";
inline constexpr char kBrowserShowExtensionsKey[] = "browser.showExtensions";
inline constexpr char kStandalonePreviewLevelKey[] = "audio.standalonePreviewLevelDb";
inline constexpr double kStandalonePreviewLevelDb = -12.;
/// SC-548: Automation Arm belongs to the application, not the song (Live 12).
inline constexpr char kAutomationArmedKey[] = "record.automationArmed";

/// Every setting, including internal preferences. Displayed rows keep their
/// page order and display order.
[[nodiscard]] const std::vector<Setting>& registry();
[[nodiscard]] const Setting* find(std::string_view key);

/// The pages, in the order the Settings window lists them (R-01): Live's ten tabs in
/// Live's order, then ADI's own in the registry's order (ADR-0203 d11).
[[nodiscard]] std::vector<std::string> pages();

/// R-02: every setting whose label, help text or key contains each word of
/// `query`, case-insensitively (ASCII folding; the labels are English today).
[[nodiscard]] std::vector<const Setting*> search(std::string_view query);

/// Is `v` a legal value for `s`? `why` says what is wrong when it is not.
[[nodiscard]] bool validate(const Setting& s, const Value& v, std::string& why);

}  // namespace adi::settings
