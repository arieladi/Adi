// SPDX-License-Identifier: GPL-3.0-or-later
//
// The graph builder: a project's routing topology, derived from a `rows::Model`.
//
// PURE, AND DELIBERATELY NOT A `Graph`. `planGraph` returns a description —
// which nodes exist, what feeds what, which bus, and which node is the output —
// and instantiates nothing. Three reasons, in order of how much they matter:
//
//   1. The real nodes DO NOT EXIST YET. A track node needs clip playback and a
//      device chain; neither is built. A planner that returned a live `Graph`
//      would have to invent placeholder nodes, and the shape of the plan would
//      then be a property of the placeholders.
//   2. Topology is where the rules live. ADR-0044's auto-routing, ADR-0065's
//      absence-means-default, ADR-0045's indifference to what a track contains
//      — all of them are decisions about *edges*, and every one can be checked
//      against a hand-built Model with no audio anywhere near it.
//   3. It keeps the seam the rest of the engine already has: `rows::Model` is a
//      value, `buildTree` is pure, `buildSnapshot` is pure, and this is the
//      third thing that turns the same value into a different shape.
//
// Realising a plan into a `Graph` is a later step and a small one: walk the
// nodes, construct, `connect`, `setOutput`. The part worth testing is here.

#pragma once

#include "adi/engine/graph.hpp"
#include "adi/store_rows.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

namespace adi::engine {

/// What a planned node will become. The distinction is not cosmetic: a group
/// sums and has no content of its own (ADR-0044), and the master is the one
/// node whose output leaves the graph.
enum class PlannedKind { Track, Group, Return, Vca, Master };

[[nodiscard]] const char* toString(PlannedKind) noexcept;

struct PlannedNode {
    std::int64_t trackId = 0;
    PlannedKind kind = PlannedKind::Track;
    std::string name;

    /// How the destination was arrived at, so a reader of the plan can tell a
    /// materialised default from a decision (ADR-0065).
    enum class Route { None, Default, Auto, User };
    Route route = Route::None;
    int externalFirst = -1; // first physical channel, zero based, -1 if unaddressable
    bool externalMono = false;
};

/// Where on its source track an edge leaves (ADR-0203 d3). A main or default
/// edge leaves at the Tail, the end of the chain, as every edge did before
/// sends; a send leaves at PostFader (Post) or PostFx (Pre); Live's three tap
/// points for routing are PreFx, PostFx and PostMixer.
enum class Tap : std::uint8_t {
    Tail,        ///< after everything: the track's output
    PreFx,       ///< the instrument's output, before the audio effects
    PostFx,      ///< after the audio effects, before the fader: a Pre send
    PostFader,   ///< after the fader, pan and mute: a Post send
    PostMixer,   ///< after the mixer, solo included
    PluginOutput, ///< secondary instrument output, identified by TrackAudioInput
};

struct PlannedEdge {
    std::size_t from = 0;      ///< index into GraphPlan::nodes
    std::size_t to = 0;
    Bus bus = Bus::Main;
    std::string kind;          ///< the `routing.kind` that produced it, or "default"
    /// The send or device-key routing row, 0 for implicit main edges. A send
    /// or key plays through a node of its own, which the realiser identifies
    /// by this stable row id.
    std::int64_t routingId = 0;
    Tap tap = Tap::Tail;
    /// A return's send into itself, Live's feedback loop (ADR-0203 d3), or the
    /// row that closes a ring of returns (SC-619, ADR-0283 d16). It is not an
    /// edge of the topology -- the
    /// realiser closes it through a ring a block long, outside the graph's
    /// order -- so no cycle check counts it.
    bool feedback = false;
    // A device key ends inside the destination chain, not at its junction.
    // Its actual node DAG, including legitimate Pre FX self-keys, is checked
    // by Graph. Track-level cycle arithmetic must not invent a junction edge.
    std::int64_t keyDevice = 0;
    double keyGainDb = 0, keyPan = 0;
};

struct GraphPlan {
    std::vector<PlannedNode> nodes;
    std::vector<PlannedEdge> edges;

    /// The master. Unset when a project has none, which is legal — a project
    /// mid-construction — and means the plan cannot be realised yet.
    std::optional<std::size_t> output;

    /// True when the routing has a cycle. Also named in `problems`, but as a
    /// FLAG rather than only as prose: realisation has to refuse a cyclic plan
    /// before it constructs anything, and deciding that by matching a sentence
    /// makes the refusal depend on the wording of an error message.
    bool cycle = false;

    /// True when the routing has a cycle once each Audio From route counts as
    /// its receiver waiting for its source (`cycle` implies it). `cycle` leaves
    /// those routes out: the realiser drops the input that would close a loop
    /// rather than refuse the plan. Ops refuse to store such a route.
    /// This count also takes device keys and drum return sends, which the
    /// realiser joins before any Audio From route. A key counts as entering
    /// its whole track, since the keyed device may be the instrument a pre_fx
    /// tap follows. A loop of those alone, with no Audio From in it, is left
    /// to the realiser as before.
    bool cycleWithInputs = false;

    /// The tracks on a loop that `cycleWithInputs` counts, in id order: those
    /// on a loop through an Audio From route, and those on a `cycle`. Empty
    /// exactly when `cycleWithInputs` is false. An edit adds a loop when it
    /// puts a track on one that was not on one before (`addsLoopTrack`).
    std::vector<std::int64_t> loopTracks{};

    /// Everything that could not be planned, named rather than dropped: a
    /// routing row pointing at a track that is not there, a cycle, an endpoint
    /// kind this version does not understand. A plan that silently omitted them
    /// would be a project that silently lost a connection.
    std::vector<std::string> problems;

    [[nodiscard]] std::optional<std::size_t> indexOf(std::int64_t trackId) const;

    /// Recorder-only endpoints. They do not contribute an edge to the graph.
    std::vector<std::pair<std::int64_t, rows::TrackAudioInput>> trackInputs{};
};

/// Owner-side index of the persisted device hierarchy. The Model outlives it.
class DeviceLayout {
public:
    explicit DeviceLayout(const rows::Model&);
    [[nodiscard]] std::optional<std::int64_t> trackOf(std::int64_t device) const noexcept;
    [[nodiscard]] const rows::Device* device(std::int64_t id) const noexcept;
    [[nodiscard]] const rows::Device* unsupportedRack(std::int64_t id) const noexcept;
    [[nodiscard]] std::span<const rows::DeviceChain* const> trackChains(std::int64_t track) const noexcept;
    [[nodiscard]] std::span<const rows::DeviceChain* const> rackChains(std::int64_t rack) const noexcept;
    [[nodiscard]] std::span<const rows::Device* const> devices(std::int64_t chain) const noexcept;

private:
    bool drumRackStorage_ = false;
    std::unordered_map<std::int64_t, const rows::Device*> byDevice_;
    std::unordered_map<std::int64_t, const rows::DeviceChain*> byChain_;
    std::unordered_map<std::int64_t, std::vector<const rows::DeviceChain*>> trackChains_, rackChains_;
    std::unordered_map<std::int64_t, std::vector<const rows::Device*>> devices_;
};

/// Derive the topology. Total: no input produces a failure to return, including
/// a cycle, a missing master, or routing that names nothing.
///
/// Deterministic: the same Model always yields the same plan, in the same
/// order. Nodes come out in track-id order rather than in `Model` order,
/// because ADR-0021's oracle compares bytes and a plan that depended on row
/// order would make the graph depend on how SQLite happened to return rows.
[[nodiscard]] GraphPlan planGraph(const rows::Model&);

/// True when `after` puts a track on a loop (`GraphPlan::loopTracks`) that is
/// not in `before`, the loop tracks of the song before an edit. A song that
/// already holds a loop still takes an edit that adds none, and the edit that
/// clears it, while a second loop elsewhere is refused.
[[nodiscard]] bool addsLoopTrack(std::span<const std::int64_t> before, const GraphPlan& after);

}  // namespace adi::engine
