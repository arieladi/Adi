// SPDX-License-Identifier: GPL-3.0-or-later
//
// The immutable project model the audio thread reads. ADR-0010, ADR-0019.
//
// This is NOT the `.adi` and NOT the SQLite row set. It is what the audio thread
// is allowed to see: plain data, already resolved, with no handles to anything
// that could block. The store loads into this; the audio thread never reaches
// past it.
//
// STRUCTURAL SHARING IS THE POINT, NOT AN OPTIMISATION
//
// ADR-0019 rejected "rebuild the world on every edit" because it is O(project)
// per publication, which reintroduces inside the engine exactly the cost
// ADR-0001 exists to avoid in the file. A 200-track project does not survive
// rebuilding every track because one fader moved.
//
// So nodes are shared_ptr<const>, and a new snapshot reuses every node that did
// not change. Editing one clip copies the path from root to that clip — its
// track, and the snapshot — and shares the other 199 tracks by pointer. The
// snapshot is then a cheap root, and publication costs what the edit cost.
//
// Everything here is `const` after construction. Not by convention: the audio
// thread holds a `const T*` and the builders return `shared_ptr<const>`, so
// mutating a live snapshot does not compile.

#pragma once
#include <array>

#include "adi/controller_data.hpp"
#include "adi/dsp/colorcab.hpp"
#include "adi/store_rows.hpp"
#include "adi/midi_output_route.hpp"
#include "adi/engine/publisher.hpp"
#include "adi/engine/automation_snapshot.hpp"
#include "adi/engine/clip_fade.hpp"
#include "adi/textproj.hpp"
#include "adi/tempo_ramp.hpp"
#include "adi/transport_settings.hpp"
#include "adi/controller_layout.hpp"
#include "adi/track_recording.hpp"
#include "adi/cue_settings.hpp"

#include <cstdint>
#include <cstddef>
#include <memory>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include "adi/return_send_tap.hpp"

namespace adi {
class Store;
namespace rows { struct TempoEvent; }
namespace clip_volume { struct Point; }
}

namespace adi::engine {

/// A tempo event, resolved. SPEC §4.4.
struct TempoEvent {
    std::int64_t posTicks = 0;
    double bpm = 120.0;
    int curve = 0;
    double tension = 0.0;
    std::optional<TempoRampSpan> rampSpan = std::nullopt;

    // Compared by value so a rebuilt tempo map that happens to be identical can
    // be shared with the previous snapshot rather than replacing it.
    friend bool operator==(const TempoEvent&, const TempoEvent&) = default;
};

/// The tempo map, shared between snapshots whenever it has not changed — which
/// is almost always, since tempo edits are rare and fader moves are not.
struct TempoMap {
    std::vector<TempoEvent> events;   // sorted by posTicks, always has one at 0
    [[nodiscard]] static TempoMap fromRows(std::span<const rows::TempoEvent>);

    /// Ticks to seconds, integrating the map. Pure and allocation-free, so the
    /// audio thread may call it.
    [[nodiscard]] double ticksToSeconds(std::int64_t ticks) const noexcept;
    [[nodiscard]] std::int64_t secondsToTicks(double seconds) const noexcept;
    /// Continuous projection for fractional positions between the stored ticks.
    [[nodiscard]] long double secondsAtPosition(long double ticks) const noexcept;
    [[nodiscard]] long double positionAtSeconds(long double seconds) const noexcept;
    /// Project an integer nanosecond, preserving an exact tick rounded to those bytes.
    [[nodiscard]] std::int64_t storedNanosecondsToTicks(std::int64_t nanos) const noexcept;
    [[nodiscard]] double bpmAt(std::int64_t ticks) const noexcept;
};

struct AudioMediaIdentity {
    std::string contentHash;
    std::optional<std::int64_t> sampleRate,channels,frames;
    bool missing=false; // stored pool flag, not a fresh filesystem probe
    std::string originalName{};
    std::optional<std::int64_t> bitDepth{};
    friend bool operator==(const AudioMediaIdentity&,const AudioMediaIdentity&)=default;
};
struct AudioClipSource {
    std::int64_t mediaId=0,sourceStartFrames=0,sourceLengthFrames=0,channelMode=0;
    bool warpEnabled=false,reverse=false,hasPitchEdits=false;
    std::string warpMode;
    std::optional<std::vector<std::byte>> warpMarkers; // NULL differs from empty
    double transposeSemis=0,formantShift=0;
    std::optional<AudioMediaIdentity> mediaInfo; // absent if pool row is missing
    std::optional<bool> ramMode; // absent in a song older than schema 1.34 (SC-219)
    friend bool operator==(const AudioClipSource&,const AudioClipSource&)=default;
};

struct ClipFadeHandles {
    // Distances inward from the corresponding clip edge in musical ticks.
    std::int64_t zeroTicks=0,peakTicks=0;
    friend bool operator==(const ClipFadeHandles&,const ClipFadeHandles&)=default;
};

/// Source-time bars and clock for a MIDI clip's Arrangement lane. Immutable
/// with its ClipNode, so painting can retain the view without consulting SQL.
struct MidiClipPreview {
    struct Bar {
        std::int64_t start = 0, duration = 0;
        int key = 0;
        bool active = true;
        friend bool operator==(const Bar&,const Bar&) = default;
    };
    std::int64_t startMarker = 0, loopStart = 0, loopLength = 0;
    int low = 127, high = 0;
    std::vector<Bar> bars;
    friend bool operator==(const MidiClipPreview&,const MidiClipPreview&) = default;
};

struct ClipNode {
    std::string name;
    std::int64_t id = 0;
    std::int64_t posTicks = 0;
    std::int64_t lengthTicks = 0;
    bool muted = false;
    float gainDb = 0.0f;
    std::optional<std::int64_t> color{}; // absent inherits the track colour
    std::int64_t fadeInTicks=0,fadeOutTicks=0,fadeInCurve=1,fadeOutCurve=1;
    std::optional<double> fadeInTension,fadeOutTension;
    std::int64_t contentOffsetTicks=0;
    bool loopEnabled=false;
    std::int64_t loopStartTicks=0;
    std::optional<std::int64_t> loopLengthTicks;
    std::optional<std::int64_t> contentOffsetNs,loopBeginNs,loopEndNs,sourceEndNs;
    std::array<std::optional<std::int64_t>,4> fadeClockNs{}; // in begin/end, out begin/end, unrolled source clock
    std::array<std::optional<std::int64_t>,4> fadeClockTicks{}; // retained Warp source musical domain
    std::optional<AudioClipSource> audio;
    std::vector<controllers::Lane> controllers = {};
    ClipFadeHandles fadeInHandles,fadeOutHandles;
    // posTicks and lengthTicks are the timeline projection for either clock.
    std::int64_t timeBase=0;
    std::optional<std::int64_t> posNs,lengthNs;
    std::optional<std::int64_t> laneId{}; // null belongs to the main arrangement row
    std::shared_ptr<const MidiClipPreview> midiPreview{};
    std::optional<FadeShapes> manualFadeShapes{};
    std::shared_ptr<const std::vector<clip_volume::Point>> volumeCurve{};
};

struct TakeLaneNode {
    std::int64_t id = 0;
    std::string name;
    bool muted = false;
    friend bool operator==(const TakeLaneNode&, const TakeLaneNode&) = default;
};

// Flat, in rack and sibling order. A chain is never a new arrangement row.
struct RackChainNode {
    std::int64_t rack = 0, id = 0, parentChain = 0;
    std::string name;
    bool muted = false, soloed = false, mixAvailable = false, inMixer = false;
    double volumeDb = 0, pan = 0;
    std::optional<rack::DrumMapping> drum{};
    bool hasDevices = false;
    friend bool operator==(const RackChainNode&, const RackChainNode&) = default;
};

struct TrackNode {
    std::int64_t id = 0;
    std::int64_t parent = 0;      // 0 at the top of the tree
    std::int64_t indexInParent = 0;
    std::string kind;
    TrackRecordingOptions recording;
    std::optional<ControllerLayout> controllerLayout; // selector available for tuned MIDI tracks
    int layoutEdo = 0; // measured custom-layout controls, 0 when unavailable
    std::optional<CustomControllerLayout> customLayout;
    std::optional<std::string> role; // nullable native tracks.role; absent on older schemas
    std::optional<std::int64_t> color; // absent is distinct from explicit zero
    std::string name;            // owned; the audio thread only reads it
    bool muted = false;
    bool soloed = false;
    bool frozen = false;
    bool freezeStale = false; // authored clip volume or Auto Fades changed since the active cache
    std::int64_t frozenByGroup = 0; // the group whose cache currently replaces this track
    std::optional<std::int64_t> freezeMediaId;
    std::string freezeMode; // wet, unverified legacy flag, or empty
    float volumeDb = 0.0f;
    float pan = 0.0f;
    std::int64_t delaySamples = 0; // stored samples at Snapshot::sampleRate; ms = 1000 * samples / rate
    std::string panMode = "stereo";
    double panLeft = -1.0, panRight = 1.0;
    std::vector<std::shared_ptr<const ClipNode>> clips; // main arrangement row, ordered by position/id
    std::optional<ReturnSendTap> returnSendTap{};
    bool recordArmed = false;
    std::int64_t monitorMode = 0;
    // The enabled track-to-track main edge; absent follows the parent or Main.
    std::optional<std::int64_t> audioOutput;
    std::string outputRef{};
    rows::TrackAudioOutputMode audioOutputMode = rows::TrackAudioOutputMode::Normal;
    std::optional<rows::TrackAudioInput> audioInput;
    std::optional<rows::MidiOutput> midiOutput;
    std::optional<rows::MidiTrackOutput> midiTrackOutput{};
    std::optional<std::string> inputRef;
    std::vector<std::shared_ptr<const ClipNode>> takeClips; // same ordering; each node names its lane
    std::vector<RackChainNode> rackChains{};
    std::vector<TakeLaneNode> takeLanes; // visible order, including empty lanes
};

/// A routing row with kind='send', including disabled rows. Destinations can
/// be any track, not just returns (ADR-0203 d3). Endpoint kinds remain explicit
/// so a reader can also identify rows the planner cannot currently play.
struct SendRoute {
    std::int64_t id = 0;
    std::string sourceKind, destinationKind;
    std::int64_t sourceId = 0, destinationId = 0, order = 0;
    double gainDb = 0.0, pan = 0.0;
    bool preFader = false, enabled = true;
    std::optional<IndividualSendTap> sendTap{};
};

/// Locator/cycle metadata. Positions and lengths retain their stored units;
/// only the matching time-base columns are present. Notes/prompts are literal.
struct MarkerNode {
    std::int64_t id = 0, timeBase = 0;
    std::optional<std::int64_t> posTicks, posNs, lengthTicks, lengthNs, color;
    std::string name, kind, note, prompt;
    friend bool operator==(const MarkerNode&, const MarkerNode&) = default;
};

/// A remark with its owning track resolved once per rebuild. Orphaned
/// anchors remain visible; a parameter need not have a plugin_params row.
struct RemarkNode {
    std::int64_t id=0,targetId=0,createdUtc=0;
    std::string targetKind,author,actorDetail,text;
    std::optional<std::string> paramId;
    bool resolved=false,anchorMissing=false;
    std::optional<std::int64_t> trackId;
    friend bool operator==(const RemarkNode&,const RemarkNode&)=default;
};

/// Assigned built-in media slot. State hash caches immutable metadata across
/// rebuilds; file presence and pool metadata are refreshed off the callback.
struct SampleSlotNode {
    std::int64_t deviceId=0;
    std::int32_t slot=0;
    std::string name,uid,mediaHash,stateHash,problem,fileName;
    std::optional<std::int64_t> mediaId;
    bool empty=true,missing=false,hasDerivedState=false,filePresent=false;
    // Display-only, logarithmic 20 Hz to 20 kHz bins of the stored colour target.
    std::vector<float> colorCabResponse;
    dsp::ColorCabOptions colorCabOptions;

    friend bool operator==(const SampleSlotNode&,const SampleSlotNode&)=default;
};

/// What the audio thread sees. Derives from Sequenced so the publisher can
/// stamp it; nothing else touches `seq`.
struct Snapshot : Sequenced {
    std::shared_ptr<const TempoMap> tempo;
    // Read-only view of tempo_map for Main's chooser. Never a playback automation lane.
    std::shared_ptr<const AutomationLaneNode> songTempo;
    std::vector<std::shared_ptr<const TrackNode>> tracks;
    // Sorted by persistent id, not a display order. Filter by trackId or the
    // raw target address; unresolved anchors retain all their text/metadata.
    // SC-367. Absent until the Info Text schema step. Remarks remain independent.
    using InfoOwner = std::pair<std::string, std::int64_t>;
    using InfoText = std::map<InfoOwner, std::string>;
    std::shared_ptr<const InfoText> objectInfo;
    std::vector<std::shared_ptr<const RemarkNode>> remarks;
    // All routing kinds, including disabled rows. Zero if no positive id.
    // Observation only: caller must guard INT64_MAX and reserve pending ids.
    std::int64_t maxRoutingId = 0;
    // All clips, including Session View slot clips omitted from TrackNode::clips.
    std::int64_t maxClipId = 0;
    std::vector<std::shared_ptr<const SampleSlotNode>> sampleSlots;
    int sampleRate = 44100;
    struct ScaleMode {
        bool enabled = true;
        int root = 0;
        std::string scale = "major";
    };
    std::optional<ScaleMode> scaleMode; // absent before schema 1.39
    std::optional<int> timeRulerFormat; // absent before schema 1.38
    TransportSettings transport;
    std::vector<std::shared_ptr<const MarkerNode>> markers; // id order, not a mixed-units display order
    std::vector<std::shared_ptr<const AutomationLaneNode>> automationLanes; // lane id order
    bool automationOverridden = false; // session state supplied at rebuild, never saved
    CueSettings cue;
    // SQL pos_ticks maps to Meter::start_ticks. Copied with the root on every
    // build, while unchanged tracks/clips/tempo retain structural sharing.
    std::vector<textproj::Meter> meters;
    // Sorted by routing id for stable identity, not by the window's return
    // order. Unchanged rows share nodes across rebuilds, as tracks/clips do.
    std::vector<std::shared_ptr<const SendRoute>> sends;

    [[nodiscard]] const TrackNode* findTrack(std::int64_t id) const noexcept;
    [[nodiscard]] bool anySoloed() const noexcept;
    [[nodiscard]] const MarkerNode* findMarker(std::int64_t id) const noexcept;
    [[nodiscard]] const AutomationLaneNode* findAutomationLane(std::int64_t id) const noexcept;
};

/// Builds snapshots, reusing nodes from the previous one.
///
/// Kept as a class rather than a free function because the reuse needs the
/// previous snapshot, and threading that through every call site is how someone
/// eventually passes the wrong one and silently loses sharing — the failure
/// being slower, not wrong, which is the kind nobody notices.
class SnapshotBuilder {
public:
    /// probeMediaFiles=false captures stored media metadata without filesystem
    /// probes; rollback-preview capture uses this mode and prepares readers later.
    /// Reads the whole project. Use for the first snapshot, or after a change
    /// too broad to describe.
    static std::unique_ptr<Snapshot> fromStore(const Store&, const std::set<std::int64_t>& overridden = {}, bool probeMediaFiles = true);

    /// Reads the project but reuses every node from `previous` that is
    /// unchanged. Returns a snapshot sharing structure with it.
    static std::unique_ptr<Snapshot> fromStore(const Store&, const Snapshot& previous,
                                              const std::set<std::int64_t>& overridden = {}, bool probeMediaFiles = true);

    /// Reproject the notes of one already-present MIDI clip after a targeted
    /// note edit. Reuses the arrangement clock and the unrelated nodes.
    /// Returns null when the edited clip cannot be resolved in the view.
    static std::shared_ptr<const Snapshot> withMidiClipNotes(const Store&,
        const std::shared_ptr<const Snapshot>& previous, std::int64_t clipId);

    /// How many nodes the two snapshots share by pointer. For tests: the sharing
    /// claim above is checkable, so it is checked.
    static std::size_t sharedNodeCount(const Snapshot&, const Snapshot&);
};

using ProjectPublisher = SnapshotPublisher<Snapshot>;

}  // namespace adi::engine
