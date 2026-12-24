// SPDX-License-Identifier: GPL-3.0-or-later
//
// Typed rows for the tables the text projection reads — the layer between
// SQLite and anything that wants to know what is in a project.
//
// Why this exists as its own file rather than as queries inside the projector:
//
//   1. `textproj.hpp` argues in its own header comment that the store adapter
//      is a separate concern, and that the pure part must stay testable
//      without a database (ADR-0010). Keeping the rows here means
//      `buildTree(const Model&)` is a total function of a plain value, so the
//      adapter's own logic is testable without SQLite too, and only
//      `readModel` touches a database at all.
//   2. The projection is not the only consumer. The agent's projection
//      (AI-AGENT §4) wants the same rows in a different shape, and so will the
//      engine's snapshot builder eventually. A second `SELECT name, muted …`
//      in a second file is how two views of a project quietly disagree.
//
// Nullable columns are `std::optional`, not sentinels. SQLite's NULL is a real
// third state here — `clips.lane_id` NULL means "not in a lane", and -1 would
// mean "lane number minus one" to anyone reading it a year from now.
//
// Rows carry ids. The PROJECTION must not emit them (TEXT-PROJECTION §2), but
// the adapter needs them to resolve parent_id, alias_of and routing endpoints
// into node indices. They stop here.

#pragma once
#include "adi/note_variation.hpp"

#include "adi/midi_program.hpp"
#include <array>

#include "adi/controller_layout.hpp"
#include "adi/track_recording.hpp"
#include "adi/rack_zones.hpp"
#include "adi/tempo_ramp.hpp"
#include "adi/clip_warp_settings.hpp"
#include "adi/return_send_tap.hpp"
#include "adi/engine/clip_fade.hpp"

#include "adi/controller_data.hpp"
#include "adi/midi_output_route.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace adi {
class Store;
namespace clip_edit { struct ProjectPitchEditsRead; }
}

namespace adi::engine {
enum class Tap : std::uint8_t;
}

namespace adi::rows {

// --- Layer 0/1: the project itself ------------------------------------------

struct Project {
    std::int64_t id = 1;
    std::string name;
    std::int64_t sampleRate = 48000;
    std::int64_t ppq = 5765760;
    std::int64_t lengthTicks = 0;
    std::string author;
    std::string notes;
};

struct TempoEvent {
    std::int64_t posTicks = 0;
    double bpm = 120.0;
    std::int64_t curve = 0;
    double tension = 0.0;
    std::optional<TempoRampSpan> rampSpan = std::nullopt;
};

struct TimeSignature {
    std::int64_t posTicks = 0;
    std::int64_t numerator = 4;
    std::int64_t denominator = 4;
};

// ADR-0178: complete relational scale context for deterministic projection.
struct TuningSystem {
    std::int64_t id=0;
    std::string name,source,description;
    double periodCents=1200;
};
struct TuningDegree {
    std::int64_t tuningId=0,degree=0;
    double cents=0;
    std::string name;
};
struct KeyEvent {
    std::int64_t id=0,posTicks=0,root=0,mask=2741;
    std::string scaleId="major";
};
struct KeyTuning {std::int64_t keyId=0,tuningId=0;};
struct KeyDegree {std::int64_t keyId=0,degree=0;};

// --- Layer 1: tracks and their mixer strip ----------------------------------

enum class TrackAudioOutputMode : std::uint8_t { Normal, SendsOnly, ExtOut };
inline constexpr std::array<std::string_view, 3> kTrackAudioOutputModeKeys{"normal", "sends_only", "ext_out"};

// Physical channel numbers are decimal and unbounded in the file (ADR-0288).
inline bool validOutputRef(std::string_view ref) {
    if (ref.starts_with("ext:stereo:")) ref.remove_prefix(11);
    else if (ref.starts_with("ext:mono:")) ref.remove_prefix(9);
    else return false;
    return !ref.empty() && ref.front() != '0' && ref.find_first_not_of("0123456789") == ref.npos;
}

struct TrackAudioInput {
    std::int64_t sourceTrack = 0;
    engine::Tap tap{};
    std::int64_t sourceDevice = 0;
    std::uint32_t outputIndex = 0;
    bool operator==(const TrackAudioInput&) const = default;
};

struct Track {
    std::int64_t id = 0;
    std::optional<std::int64_t> parentId;
    std::int64_t indexInParent = 0;
    std::string kind;
    std::string name;
    std::optional<std::int64_t> color;
    std::int64_t timeBase = 0;
    bool frozen = false;
    bool locked = false;
    bool muted = false;
    bool soloed = false;
    bool soloDefeat = false;
    bool recordArmed = false;
    std::int64_t monitorMode = 0;
    std::optional<std::string> inputRef;
    std::int64_t automationMode = 0;
    std::optional<std::int64_t> freezeMediaId;
    TrackRecordingOptions recording;
    ControllerLayout layout = ControllerLayout::All;
    std::optional<ReturnSendTap> returnSendTap{};
    TrackAudioOutputMode audioOutputMode = TrackAudioOutputMode::Normal;
    std::optional<MidiTrackOutput> midiTrackOutput{};
    std::optional<TrackAudioInput> audioInput{};
    std::string outputRef{};
};

/// One row, inlined onto its track by the projection (TEXT-PROJECTION §2): the
/// relation is 1:1 and the id adds nothing a reader wants to see.
struct MixerStrip {
    std::int64_t trackId = 0;
    double volumeDb = 0.0;
    double pan = 0.0;
    std::int64_t panLaw = 0;
    double width = 1.0;
    double inputGainDb = 0.0;
    bool phaseInvert = false;
    std::int64_t delaySamples = 0;
    std::optional<std::int64_t> vcaGroupId;
    std::string panMode = "stereo";
    double panLeft = -1.0, panRight = 1.0;
};

/// ADR-0174: native analog summing on a group track (schema 1.7).
struct GroupSumming {
    std::int64_t trackId = 0;
    bool enabled = false;
    std::string flavor = "console9";
    double driveDb = 0.0;
};

struct Lane {
    std::int64_t id = 0;
    std::int64_t trackId = 0;
    std::int64_t ord = 0;
    std::string name;
    std::string kind;
    bool muted = false;
    bool isCompTarget = false;
};

// --- Layer 1: clips and their content ---------------------------------------

struct Clip {
    std::int64_t id = 0;
    std::int64_t trackId = 0;
    std::optional<std::int64_t> laneId;
    std::string kind;
    std::string name;
    std::optional<std::int64_t> color;
    std::int64_t timeBase = 0;
    std::optional<std::int64_t> posTicks;
    std::optional<std::int64_t> posNs;
    std::optional<std::int64_t> lengthTicks;
    std::optional<std::int64_t> lengthNs;
    bool loopEnabled = false;
    std::int64_t loopStartTicks = 0;
    std::optional<std::int64_t> loopLenTicks;
    std::int64_t contentOffsetTicks = 0;
    bool muted = false;
    double gainDb = 0.0;
    std::int64_t fadeInTicks = 0;
    std::int64_t fadeOutTicks = 0;
    std::int64_t fadeInCurve = 1;
    std::int64_t fadeOutCurve = 1;
    std::optional<std::int64_t> aliasOf;
    std::optional<double> fadeInTension, fadeOutTension;
    std::optional<std::int64_t> contentOffsetNs,loopBeginNs,loopEndNs,sourceEndNs;
    std::array<std::optional<std::int64_t>,4> fadeClockNs{}; // in begin/end, out begin/end, unrolled source clock
    std::optional<std::int64_t> endMarkerTicks; // optional N33 properties, when available
    std::array<std::optional<std::int64_t>,4> fadeClockTicks{}; // retained Warp source musical domain
    std::optional<std::int64_t> signatureNumerator = {}, signatureDenominator = {};
    std::optional<std::int64_t> scaleRoot = {}, scaleMask = {};
    std::optional<std::string> scaleId = {};
    std::optional<engine::FadeShapes> manualFadeShapes{};
    MidiProgram midiProgram{};
    bool operator==(const Clip&) const = default;
};

// SC-219 is staged until the project format includes the per-source switch.
[[nodiscard]] bool clipRamAvailable(const Store& store);

struct AudioClip {
    std::int64_t clipId = 0;
    std::int64_t mediaId = 0;
    std::int64_t srcStartFrames = 0;
    std::int64_t srcLenFrames = 0;
    bool warpEnabled = false;
    std::string warpMode;
    double transposeSemis = 0.0;
    double formantShift = 0.0;
    bool reverse = false;
    std::int64_t channelMode = 0;
    std::optional<std::vector<std::byte>> warpMarkers{};
    bool ramMode = false;
    ClipWarpSettings warpSettings{};
    bool operator==(const AudioClip&) const = default;
};

/// A note, already decoded out of its clip's `ANOT` blob. The projection never
/// sees a blob; it sees notes.
struct Note {
    std::int64_t clipId = 0;
    std::int64_t startTicks = 0;
    std::int64_t durTicks = 0;
    std::int64_t key = 0;
    std::int64_t velOn = 0;
    std::int64_t velOff = 0;
    std::int64_t channel = 0;
    std::int64_t probability = 10000;
    double tuningCents = 0.0;
    std::uint16_t flags = 0;
    // Persisted ANOT identity, independent of vector order or prepared clock.
    std::uint64_t noteId = 0;
    NoteVariation variation{};
};

// --- Layer 1: the rest ------------------------------------------------------

struct Marker {
    std::int64_t id = 0;
    std::int64_t timeBase = 0;
    std::optional<std::int64_t> posTicks;
    std::optional<std::int64_t> posNs;
    std::optional<std::int64_t> lengthTicks;
    std::optional<std::int64_t> lengthNs;
    std::string name;
    std::optional<std::int64_t> color;
    std::string kind;
    std::string note = {}, prompt = {};
};

struct Media {
    std::int64_t id = 0;
    std::string hashBlake3;
    std::string origName;
    std::optional<std::string> relPath;
    std::optional<std::int64_t> sampleRate;
    std::optional<std::int64_t> channels;
    std::optional<std::int64_t> frames;
    std::string format;
    std::optional<std::int64_t> bitDepth;
    bool embedded = false;
    bool missing = false;
    bool operator==(const Media&) const = default;
};

struct Routing {
    std::int64_t id = 0;
    std::string srcKind;
    std::int64_t srcId = 0;
    std::string dstKind;
    std::int64_t dstId = 0;
    std::string kind;
    std::int64_t ord = 0;
    double gainDb = 0.0;
    double pan = 0.0;
    bool preFader = false;
    bool enabled = true;
    /// 'auto' (grouping owns it) or 'user' (the user does). ADR-0044/ADR-0065:
    /// the difference decides whether re-parenting may rewrite the row, so a
    /// planner that cannot see it cannot honour the rule.
    std::string origin = "user";
    std::optional<bool> storedPreFader{}; // set when a return policy overrides the raw row
    std::optional<IndividualSendTap> sendTap{};
    std::string keyTap = "post_mixer"; // routing_key_taps absent: ADR-0203 d3
    std::optional<MidiOutput> midiOutput{};
};

// --- the whole readable project ---------------------------------------------

/// Everything `buildTree` needs, and nothing that needs a database to reach.
///
/// Deliberately a value: it is read once, under one SQLite read transaction, so
/// the projection cannot see half of one edit and half of the next. A projector
/// that queried lazily would be racing a writer on the same connection, and
/// would produce a file that never existed.
/// `plugin_refs`: the identity a device row points at. Wider than what ADI
/// hosts (SPEC §7.4): an `au` row opens as a placeholder, never as nothing.
struct PluginRef {
    std::int64_t id = 0;
    std::string format;
    std::string uid;
    std::string vendor;
    std::string name;
    std::string version;
    std::string subtype;
    std::string pathHint;
    bool isShell = false;
    std::optional<std::int64_t> shellId;
};

struct DrumSend {
    std::int64_t id = 0;
    std::optional<std::int64_t> returnChain, returnTrack;
    double gainDb = 0;
};

/// `device_chains`: exactly one owner, a track or a rack device (the schema's
/// CHECK). A chain directly on a track IS that track's signal path.
struct DeviceChain {
    std::int64_t id = 0;
    std::optional<std::int64_t> parentDeviceId;
    std::optional<std::int64_t> trackId;
    std::int64_t ord = 0;
    std::string name;
    bool muted = false;
    bool soloed = false;
    std::optional<std::int64_t> color;
    rack::Zones zones{};
    std::optional<rack::DrumMapping> drum{};
    std::vector<DrumSend> drumSends{};
    double volumeDb = 0.0, pan = 0.0;
};

/// `devices`: one row per device in a chain, in `ord` order. Read in
/// (chain, ord, id) order so a consumer can walk a chain without sorting.
struct Device {
    std::int64_t id = 0;
    std::int64_t chainId = 0;
    std::int64_t ord = 0;
    std::optional<std::int64_t> pluginRefId;
    std::string name;
    bool enabled = true;
    bool isRack = false;
    std::optional<std::string> rackKind;
    std::string presetName;
    std::int64_t latencySamples = 0;
    std::optional<std::int64_t> remoteHostId;
    bool alwaysProcess = false;
    bool missing = false;
};

/// `plugin_params`: the missing-plugin safety net (SPEC §7.1), and the
/// values a placeholder answers `getParam` with.
struct PluginParam {
    std::int64_t deviceId = 0;
    std::string paramId;
    std::string name;
    double normalized = 0.0;
    std::optional<double> real;
    std::string display;
    std::string unit;
    std::int64_t flags = 0;
};

/// `plugin_state`: a role and a HASH. The bytes stay in `state_blobs` and
/// come through `Store::getStateBlob` when a loader wants them -- the model
/// is re-read after every edit (ADR-0090 d2) and a sampler's state is not
/// something to re-read on every edit.
struct PluginState {
    std::int64_t deviceId = 0;
    std::string role;
    std::string hash;
    std::string formatHint;
};

/// `device_expression_routes` (ADR-0146, schema 1.4): the route a device
/// plays with. A device with no row is Auto.
struct DeviceRoute {
    std::int64_t deviceId = 0;
    std::string route;   ///< note_expression | mpe_midi | plain
};

/// `device_panels` / `device_panel_params` (ADR-0154, schema 1.5): a
/// configured plug-in panel and its parameters in order. A device with no
/// DevicePanel is on Live's default (panel.hpp resolves it).
struct DevicePanel {
    std::int64_t deviceId = 0;
    std::vector<std::string> params;   ///< in `ord` order; may be empty
};

/// `remarks` (ADR-0131, schema 1.2): a note anchored to a track, a clip or a
/// device, and through `paramId` to one of a device's parameters. The anchor
/// is polymorphic, like a routing endpoint, so it may name nothing; the
/// projection then shows it unresolved rather than dropping it (ADR-0139).
struct Remark {
    std::int64_t id = 0;
    std::string targetKind;
    std::int64_t targetId = 0;
    std::optional<std::string> paramId;
    std::string author = "user";
    std::string actorDetail;
    std::string text;
    std::int64_t createdUtc = 0;
    bool resolved = false;
};

/// `automation_lanes` (SPEC §6.3.3, ADR-0159): what a lane controls and how
/// its values read. Its points live in `AutomationData`.
struct AutomationLane {
    std::int64_t id = 0;
    std::string ownerKind;           ///< track | device | clip | project | routing
    std::int64_t ownerId = 0;
    std::string paramRef;
    std::string paramName;
    std::int64_t timeBase = 0;       ///< 0 ticks, 1 nanoseconds
    std::string valueDomain = "normalized";
    std::string unit;
    double defaultValue = 0.0;
    std::optional<double> minValue;
    std::optional<double> maxValue;
    bool enabled = true;
    bool filterType11 = false; // SC-480, from the lane-scoped essential extension
};

/// `automation_data`: one AAUT stream per lane, or per lane and clip for a
/// clip envelope. Kept as the stored bytes: the engine's compiler validates
/// and decodes them (engine/automation.hpp), and a reader that decoded here
/// would have to decide what a bad point means twice.
struct AutomationData {
    std::int64_t laneId = 0;
    std::optional<std::int64_t> clipId;
    std::vector<std::byte> blob;
    std::int64_t id = 0;
};

struct AutomationSegmentRange {
    std::int64_t id=0,dataId=0,recordIndex=0;
    std::optional<std::int64_t> clipId;
    double progressBegin=0,progressEnd=1,sourceFirst=0,sourceLast=0;
};

struct Model {
    Project project;
    std::vector<TempoEvent> tempo;
    std::vector<TimeSignature> signatures;
    std::vector<TuningSystem> tunings;
    std::vector<TuningDegree> tuningDegrees;
    std::vector<KeyEvent> keyEvents;
    std::vector<KeyTuning> keyTunings;
    std::vector<KeyDegree> keyDegrees;
    std::vector<Track> tracks;
    std::vector<MixerStrip> strips;
    std::vector<Lane> lanes;
    std::vector<Clip> clips; // Arrangement main and take lanes
    std::vector<Clip> slotClips;
    std::vector<AudioClip> audioClips;
    std::vector<Note> notes;
    std::vector<Note> slotNotes;
    std::vector<std::string> slotProblems;
    std::vector<controllers::Lane> controllers;
    std::vector<Marker> markers;
    std::vector<Media> media;
    std::vector<Routing> routing;
    std::vector<PluginRef> pluginRefs;
    bool drumRackStorage = false;
    std::vector<DeviceChain> deviceChains;
    std::vector<Device> devices;
    std::vector<PluginParam> pluginParams;
    std::vector<PluginState> pluginState;
    std::vector<DeviceRoute> deviceRoutes;
    std::map<std::int64_t, engine::MpeOutputZone> deviceMpeZones{};
    std::vector<DevicePanel> devicePanels;
    bool hasPanelAxesTable = false;
    std::map<std::int64_t, std::array<std::string, 2>> panelAxes;
    std::vector<GroupSumming> summing;       ///< ADR-0174
    std::vector<Remark> remarks;
    std::vector<AutomationLane> automationLanes;   ///< by id
    std::vector<AutomationData> automationData;    ///< by lane, then clip
    std::vector<AutomationSegmentRange> automationSegmentRanges;

    /// Tables that were present but unreadable — a newer schema that dropped a
    /// column we name, a corrupt blob. Named rather than swallowed, because a
    /// projection silently missing a table is a diff that says something was
    /// deleted.
    std::vector<std::string> problems;
    // Populated only on the live Session's playback copy of this model.
    std::map<std::int64_t, std::int64_t> auditionedTakeLanes;
    // The Session's verified stale freeze roots, used by offline admission.
    std::vector<std::int64_t> staleFrozenTracks;
};

/// Read only one clip's note stream, with the same diagnostics as readModel.
void readClipNotes(Model&, const Store&, std::int64_t clipId);

/// Read a whole project. The only function in the adapter that touches SQLite.
///
/// Never throws: SQLiteCpp does, and a caller of the projection did not choose
/// that vocabulary. A table that cannot be read leaves its vector empty and
/// appends to `problems`.
[[nodiscard]] std::map<std::int64_t, ControllerLayout> readControllerLayouts(const Store&);
[[nodiscard]] std::map<std::int64_t, MidiTrackOutput> readMidiTrackOutputs(const Store&);
[[nodiscard]] std::map<std::int64_t, CustomControllerLayout> readCustomControllerLayouts(const Store&);
[[nodiscard]] Model readModel(const Store&);

struct PitchExtractionRows {
    std::vector<std::int64_t> clipIds; ///< sorted owner IDs for containment
    bool unreadable = false;
};

/// Text projection requests pitch edits and extraction markers on the same snapshot.
[[nodiscard]] Model readModel(const Store&, clip_edit::ProjectPitchEditsRead&, PitchExtractionRows&);

}  // namespace adi::rows
