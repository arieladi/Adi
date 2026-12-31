// SPDX-License-Identifier: GPL-3.0-or-later

#include "adi/engine/plan.hpp"
#include "adi/engine/process.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>

namespace adi::engine {
namespace {

PlannedKind kindOf(const std::string& trackKind) {
    if (trackKind == "master") return PlannedKind::Master;
    if (trackKind == "return") return PlannedKind::Return;
    if (trackKind == "vca")    return PlannedKind::Vca;
    if (trackKind == "group")  return PlannedKind::Group;
    // ADR-0045: 'audio', 'midi' and 'instrument' are HINTS, and the planner is
    // the place that must not read anything into them. A track is a track; what
    // it contains is a fact about its clips, not about its kind.
    return PlannedKind::Track;
}

/// Is `kind` a routing endpoint that names a track?
bool namesATrack(const std::string& kind) { return kind == "track"; }

/// The strongly connected part of each point of a graph given as successor
/// lists (Tarjan's method, without recursion so a long chain cannot overflow
/// the stack). Two points share a part exactly when each reaches the other.
std::vector<std::size_t> stronglyConnected(const std::vector<std::vector<std::size_t>>& next) {
    const std::size_t n = next.size();
    constexpr std::size_t unseen = std::numeric_limits<std::size_t>::max();
    std::vector<std::size_t> order(n, unseen), low(n, 0), part(n, unseen), stack;
    std::vector<bool> stacked(n, false);
    std::vector<std::pair<std::size_t, std::size_t>> walk;   // point, next successor to visit
    std::size_t counter = 0, parts = 0;
    const auto enter = [&](std::size_t v) {
        order[v] = low[v] = counter++;
        stack.push_back(v);
        stacked[v] = true;
        walk.emplace_back(v, 0);
    };
    for (std::size_t root = 0; root < n; ++root) {
        if (order[root] != unseen) continue;
        enter(root);
        while (!walk.empty()) {
            const std::size_t v = walk.back().first;
            if (const std::size_t at = walk.back().second++; at < next[v].size()) {
                const std::size_t w = next[v][at];
                if (w >= n) continue;
                if (order[w] == unseen) enter(w);
                else if (stacked[w]) low[v] = std::min(low[v], order[w]);
                continue;
            }
            walk.pop_back();
            if (!walk.empty()) low[walk.back().first] = std::min(low[walk.back().first], low[v]);
            if (low[v] != order[v]) continue;
            std::size_t w = unseen;
            while (w != v) {
                w = stack.back();
                stack.pop_back();
                stacked[w] = false;
                part[w] = parts;
            }
            ++parts;
        }
    }
    return part;
}

}  // namespace

const char* toString(PlannedKind k) noexcept {
    switch (k) {
        case PlannedKind::Track:  return "track";
        case PlannedKind::Group:  return "group";
        case PlannedKind::Return: return "return";
        case PlannedKind::Vca:    return "vca";
        case PlannedKind::Master: return "master";
    }
    return "track";
}

std::optional<std::size_t> GraphPlan::indexOf(std::int64_t trackId) const {
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].trackId == trackId) return i;
    return std::nullopt;
}

DeviceLayout::DeviceLayout(const rows::Model& model) : drumRackStorage_(model.drumRackStorage) {
    for (const auto& device : model.devices) {
        byDevice_.emplace(device.id, &device);
        devices_[device.chainId].push_back(&device);
    }
    for (const auto& chain : model.deviceChains) {
        byChain_.emplace(chain.id, &chain);
        if (chain.trackId && !chain.parentDeviceId) {
            trackChains_[*chain.trackId].push_back(&chain);
        } else if (chain.parentDeviceId && !chain.trackId) {
            const auto parent = byDevice_.find(*chain.parentDeviceId);
            if (parent != byDevice_.end() && parent->second->isRack)
                rackChains_[*chain.parentDeviceId].push_back(&chain);
        }
    }
    const auto order = [](auto& groups) {
        for (auto& [id, siblings] : groups)
            std::ranges::sort(siblings, [](const auto* a, const auto* b) {
                return std::tie(a->ord, a->id) < std::tie(b->ord, b->id);
            });
    };
    order(trackChains_);
    order(rackChains_);
    order(devices_);
}

std::optional<std::int64_t> DeviceLayout::trackOf(std::int64_t id) const noexcept {
    auto device = byDevice_.find(id);
    // Every valid ancestor is distinct. Bound the walk for damaged projects.
    for (std::size_t depth = 0; depth < byDevice_.size() && device != byDevice_.end(); ++depth) {
        const auto chain = byChain_.find(device->second->chainId);
        if (chain == byChain_.end()) return std::nullopt;
        const auto& row = *chain->second;
        if (row.trackId) return row.parentDeviceId ? std::nullopt : row.trackId;
        if (!row.parentDeviceId) return std::nullopt;
        device = byDevice_.find(*row.parentDeviceId);
        if (device != byDevice_.end() && !device->second->isRack) return std::nullopt;
    }
    return std::nullopt;
}

const rows::Device* DeviceLayout::unsupportedRack(std::int64_t id) const noexcept {
    const auto* row = device(id);
    for (std::size_t depth = 0; row && depth < byDevice_.size(); ++depth) {
        if (row->isRack && row->rackKind && *row->rackKind != "audio_effect" && *row->rackKind != "instrument" &&
            !(drumRackStorage_ && *row->rackKind == "drum"))
            return row;
        const auto chain = byChain_.find(row->chainId);
        if (chain == byChain_.end() || !chain->second->parentDeviceId) break;
        row = device(*chain->second->parentDeviceId);
    }
    return nullptr;
}

const rows::Device* DeviceLayout::device(std::int64_t id) const noexcept {
    const auto found = byDevice_.find(id);
    return found == byDevice_.end() ? nullptr : found->second;
}

std::span<const rows::DeviceChain* const> DeviceLayout::trackChains(std::int64_t id) const noexcept {
    const auto found = trackChains_.find(id);
    if (found == trackChains_.end()) return {};
    return found->second;
}

std::span<const rows::DeviceChain* const> DeviceLayout::rackChains(std::int64_t id) const noexcept {
    const auto found = rackChains_.find(id);
    if (found == rackChains_.end()) return {};
    return found->second;
}

std::span<const rows::Device* const> DeviceLayout::devices(std::int64_t id) const noexcept {
    const auto found = devices_.find(id);
    if (found == devices_.end()) return {};
    return found->second;
}

GraphPlan planGraph(const rows::Model& m) {
    GraphPlan plan;

    // --- nodes, in track-id order ------------------------------------------
    //
    // Sorted rather than taken in Model order: `readModel` does not ORDER BY on
    // tracks, so the row order is SQLite's business, and a plan that inherited
    // it would make the graph depend on how a query happened to come back.
    std::vector<const rows::Track*> tracks;
    tracks.reserve(m.tracks.size());
    for (const auto& t : m.tracks) tracks.push_back(&t);
    std::sort(tracks.begin(), tracks.end(),
              [](const rows::Track* a, const rows::Track* b) { return a->id < b->id; });

    std::map<std::int64_t, std::size_t> byId;
    for (const rows::Track* t : tracks) {
        PlannedNode n;
        n.trackId = t->id;
        n.kind = kindOf(t->kind);
        n.name = t->name;
        if (t->audioOutputMode == rows::TrackAudioOutputMode::ExtOut && rows::validOutputRef(t->outputRef)) {
            n.externalMono = t->outputRef.starts_with("ext:mono:");
            const auto channel = std::string_view(t->outputRef).substr(n.externalMono ? 9u : 11u);
            if (channel.size() <= 2) {
                const int first = std::stoi(std::string(channel)) - 1;
                if (first <= OutputChannelMap::maximumChannels - (n.externalMono ? 1 : 2)) n.externalFirst = first;
            }
        }
        byId[t->id] = plan.nodes.size();
        plan.nodes.push_back(std::move(n));
        if (t->audioInput)
            plan.trackInputs.emplace_back(t->id, *t->audioInput);
    }

    // The master is the graph's output. First by id when there are several,
    // and the duplicate is reported: two masters is a corrupt project, and
    // picking one silently would make which one depend on row order.
    std::vector<std::int64_t> masters;
    for (const rows::Track* t : tracks)
        if (kindOf(t->kind) == PlannedKind::Master) masters.push_back(t->id);
    if (masters.size() > 1)
        plan.problems.push_back("more than one master track; using the lowest id");
    if (!masters.empty()) plan.output = byId[masters.front()];
    else plan.problems.push_back("no master track: the plan has no output");

    // --- explicit routing ---------------------------------------------------
    //
    // Sorted for the same reason the nodes are, and because the edge order into
    // a node decides its summation order, which ADR-0056 requires to be fixed.
    std::vector<const rows::Routing*> routes;
    routes.reserve(m.routing.size());
    for (const auto& r : m.routing) routes.push_back(&r);
    std::sort(routes.begin(), routes.end(),
              [](const rows::Routing* a, const rows::Routing* b) { return a->id < b->id; });

    // Which tracks have their main output decided explicitly, and how.
    std::map<std::int64_t, PlannedNode::Route> mainDecided;
    // ADR-0203 d3: the sends, planned after every main and default edge.
    std::vector<const rows::Routing*> sends;
    std::optional<DeviceLayout> deviceLayout;

    for (const rows::Routing* r : routes) {
        // A send switched off is still planned, at its node's gate, so Enable
        // Send never moves the timing (ADR-0203 d4: nothing toggled retimes).
        if (!r->enabled && r->kind != "send") continue;

        if (r->kind == "vca") {
            // A VCA is a control relationship, not audio. It belongs to the
            // mixer, and planning it as an edge would make a fader into a
            // summing input.
            continue;
        }
        if (r->kind == "cue") {
            plan.problems.push_back("routing#" + std::to_string(r->id) +
                                    ": cue sends are not planned yet");
            continue;
        }
        if (r->kind == "send") {
            // ADR-0203 d3 reverses ADR-0072: sends and returns play, as Live,
            // compensated like every other path. Planned in a second pass,
            // below, so they never come before a main edge into the same
            // junction (ADR-0056's summation order) and never decide anyone's
            // main output.
            sends.push_back(r);
            continue;
        }

        // A hardware port is not a row and never was (SPEC 6.7). It is device
        // I/O, not a node, so it is skipped without being called an error.
        if (r->srcKind == "hw_in" || r->srcKind == "hw_out" ||
            r->dstKind == "hw_in" || r->dstKind == "hw_out")
            continue;

        if(r->kind=="sidechain" && r->dstKind=="device") {
            if (!deviceLayout) deviceLayout.emplace(m);
            const auto owner=deviceLayout->trackOf(r->dstId);
            const auto source=byId.find(r->srcId);
            const auto target=owner?byId.find(*owner):byId.end();
            if(r->srcKind!="track" || source==byId.end() || target==byId.end()) {
                plan.problems.push_back("routing#"+std::to_string(r->id)+": missing source track or key device");continue;
            }
            PlannedEdge e;e.from=source->second;e.to=target->second;e.bus=Bus::Sidechain;
            e.kind="sidechain";e.routingId=r->id;e.keyDevice=r->dstId;e.keyGainDb=r->gainDb;e.keyPan=r->pan;
            if(r->keyTap=="pre_fx")e.tap=Tap::PreFx;
            else if(r->keyTap=="post_fx")e.tap=Tap::PostFx;
            else if(r->keyTap=="post_mixer")e.tap=Tap::PostMixer;
            else {plan.problems.push_back("routing#"+std::to_string(r->id)+": unknown key tap");continue;}
            plan.edges.push_back(e);continue;
        }
        if (!namesATrack(r->srcKind) || !namesATrack(r->dstKind)) {
            plan.problems.push_back("routing#" + std::to_string(r->id) +
                                    ": endpoint kind '" + r->srcKind + "'/'" +
                                    r->dstKind + "' is not a track");
            continue;
        }

        const auto from = byId.find(r->srcId);
        const auto to = byId.find(r->dstId);
        if (from == byId.end() || to == byId.end()) {
            plan.problems.push_back("routing#" + std::to_string(r->id) +
                                    ": names a track that is not there");
            continue;
        }

        const auto group = tracks[from->second]->parentId;
        if (r->kind == "main" && tracks[from->second]->audioOutputMode != rows::TrackAudioOutputMode::Normal)
            continue;
        if (r->kind == "main" && plan.nodes[from->second].kind == PlannedKind::Return && group &&
            byId.contains(*group) && plan.nodes[byId.at(*group)].kind == PlannedKind::Group &&
            r->dstId != *group) {
            plan.problems.push_back("routing#" + std::to_string(r->id) +
                                    ": a grouped return's main output goes to its group");
            continue;
        }

        if (r->kind == "main") {
            // ADR-0065: a 'user' row is the user's own routing and a 'auto' row
            // is a materialised default. Either way the main output is decided
            // and the default does not also apply -- two main edges from one
            // track would double it into its destination.
            const auto how = (r->origin == "auto") ? PlannedNode::Route::Auto
                                                   : PlannedNode::Route::User;
            if (!mainDecided.emplace(r->srcId, how).second) {
                plan.problems.push_back("tracks#" + std::to_string(r->srcId) +
                                        " has more than one main output");
                continue;
            }
            plan.nodes[from->second].route = how;
        }
        PlannedEdge e;
        e.from = from->second;
        e.to = to->second;
        e.bus = (r->kind == "sidechain") ? Bus::Sidechain : Bus::Main;
        e.kind = r->kind;
        plan.edges.push_back(e);
    }

    // --- the default, for every track that did not decide ------------------
    //
    // ADR-0065: absence of a main row means "route to my parent, or to the
    // master if I have none". The rule, not a row -- so the common project
    // stores no routing at all and this is where its graph comes from.
    for (const rows::Track* t : tracks) {
        if (mainDecided.count(t->id) || t->audioOutputMode != rows::TrackAudioOutputMode::Normal) continue;
        if (kindOf(t->kind) == PlannedKind::Master) continue;   // the output itself
        if (kindOf(t->kind) == PlannedKind::Vca) continue;      // control, not audio

        std::optional<std::int64_t> dst;
        if (t->parentId && byId.count(*t->parentId)) dst = *t->parentId;
        else if (t->parentId) {
            plan.problems.push_back("tracks#" + std::to_string(t->id) +
                                    ": parent " + std::to_string(*t->parentId) +
                                    " does not exist");
        } else if (!masters.empty()) {
            dst = masters.front();
        }
        if (!dst) continue;   // no parent and no master: silent, and legal

        PlannedEdge e;
        e.from = byId[t->id];
        e.to = byId[*dst];
        e.bus = Bus::Main;
        e.kind = "default";
        plan.edges.push_back(e);
        plan.nodes[byId[t->id]].route = PlannedNode::Route::Default;
    }

    // --- the sends (ADR-0203 d3) --------------------------------------------
    //
    // In row-id order, after everything else. A send leaves its source after
    // the fader (Post) or before it (Pre); it plays through a node of its own -- level, pan,
    // switch -- into the destination's junction. Each one that cannot play is
    // refused AS ITS ROW, named, and the row is kept: a send that would close
    // a loop loses to the routing already there, the later row losing.
    for (const rows::Routing* r : sends) {
        const std::string ref = "routing#" + std::to_string(r->id);
        // A planned edge's routing id 0 means "not a send", everywhere after
        // this, so a send row with id 0 would play as a plain route at 0 dB.
        if (r->id == 0) {
            plan.problems.push_back(ref + ": a send needs a routing id other than 0, which the engine "
                                          "keeps for a route that is not a send; it is not planned");
            continue;
        }
        if (r->srcKind != "track" || r->dstKind != "track") {
            plan.problems.push_back(ref + ": a send's ends are tracks, not '" + r->srcKind + "'/'" +
                                    r->dstKind + "'");
            continue;
        }
        const auto from = byId.find(r->srcId);
        const auto to = byId.find(r->dstId);
        if (from == byId.end() || to == byId.end()) {
            plan.problems.push_back(ref + ": names a track that is not there");
            continue;
        }
        const PlannedKind src = plan.nodes[from->second].kind, dst = plan.nodes[to->second].kind;
        const auto groupId = tracks[to->second]->parentId;
        if (dst == PlannedKind::Return && groupId && byId.contains(*groupId) &&
            plan.nodes[byId.at(*groupId)].kind == PlannedKind::Group) {
            bool inside = false;
            auto ancestor = tracks[from->second]->parentId;
            for (std::size_t depth = 0; ancestor && depth < tracks.size(); ++depth) {
                if (*ancestor == *groupId) {
                    inside = true;
                    break;
                }
                const auto parent = byId.find(*ancestor);
                if (parent == byId.end()) break;
                ancestor = tracks[parent->second]->parentId;
            }
            if (!inside) {
                plan.problems.push_back(ref + ": a grouped return accepts sends only from inside its group");
                continue;
            }
        }
        if (src == PlannedKind::Vca || dst == PlannedKind::Vca) {
            plan.problems.push_back(ref + ": a VCA carries no audio, so it neither sends nor takes one");
            continue;
        }
        if (dst == PlannedKind::Master) {
            plan.problems.push_back(ref + ": a send into the master is refused; the track's own output is there");
            continue;
        }
        if (src == PlannedKind::Master) {
            plan.problems.push_back(ref + ": the master has no sends");
            continue;
        }
        // Only a return may feed itself (ADR-0203 d3): Live's feedback loop,
        // planned as a feedback edge and closed outside the topology. Any
        // other track into itself is a loop, and the check below cannot see a
        // loop of one, so it is refused here.
        bool feedback = r->srcId == r->dstId;
        if (feedback && src != PlannedKind::Return) {
            plan.problems.push_back(ref + ": this send would close a loop, a track into itself; only a "
                                          "return may feed itself, so it is not planned");
            continue;
        }
        // A return's own sends play as any track's do (ADR-0203 d3): off until
        // Enable Send, which is the row's switch, and into another return as
        // into anything else. Would it close a loop? Only if its destination
        // already reaches its source, over everything planned so far.
        {
            std::vector<bool> seen(plan.nodes.size(), false);
            std::vector<std::size_t> todo{to->second};
            seen[to->second] = true;
            bool loops = false;
            while (!todo.empty() && !loops) {
                const std::size_t i = todo.back();
                todo.pop_back();
                for (const PlannedEdge& e : plan.edges)
                    if (e.keyDevice==0 && !e.feedback && e.from == i && e.to < seen.size() && !seen[e.to]) {
                        if (e.to == from->second) loops = true;
                        seen[e.to] = true;
                        todo.push_back(e.to);
                    }
            }
            if (loops && src == PlannedKind::Return && dst == PlannedKind::Return) {
                // Two returns may feed each other (SC-619, ADR-0283 d16): the
                // row that closes the ring is a feedback edge, closed outside
                // the topology as a return's loop into itself is, one audio
                // block a pass (Live's comes one sample a pass).
                feedback = true;
            } else if (loops) {
                plan.problems.push_back(ref + ": this send would close a loop with the routing already "
                                              "there, so it is not planned");
                continue;
            }
        }
        PlannedEdge e;
        e.from = from->second;
        e.to = to->second;
        e.bus = Bus::Main;
        e.kind = "send";
        e.routingId = r->id;
        // Pre leaves after the effects and before the strip: the source's
        // fader, pan and track delay do not reach it (ADR-0203 d3).
        e.tap = r->preFader ? Tap::PostFx : Tap::PostFader;
        if (r->sendTap == IndividualSendTap::PreFx) e.tap = Tap::PreFx;
        if (r->sendTap == IndividualSendTap::PostFx) e.tap = Tap::PostFx;
        if (r->sendTap == IndividualSendTap::PostMixer) e.tap = Tap::PostFader;
        e.feedback = feedback;
        plan.edges.push_back(e);
    }

    // --- cycles -------------------------------------------------------------
    //
    // Found here rather than left to `Graph::prepare`, which would also refuse
    // it (ADR-0055) but only after a caller had built every node. A plan that
    // cannot be realised should say so before anything is constructed. A
    // return's feedback loop is not in the topology, so it is not counted.
    {
        const std::size_t n = plan.nodes.size();
        std::vector<std::size_t> indegree(n, 0);
        for (const auto& e : plan.edges)
            if (e.to < n && !e.feedback && e.keyDevice==0) ++indegree[e.to];

        // MIDI To creates a dependency between the two chains, without
        // sending the source track's audio to the receiver.
        std::map<std::size_t, std::size_t> midiTargets;
        for (const auto* source : tracks) {
            if (!source->midiTrackOutput) continue;
            const auto target = byId.find(source->midiTrackOutput->destination);
            if (target == byId.end()) continue;
            midiTargets.emplace(byId.at(source->id), target->second);
            ++indegree[target->second];
        }

        std::vector<std::size_t> ready;
        for (std::size_t i = 0; i < n; ++i)
            if (indegree[i] == 0) ready.push_back(i);
        std::size_t seen = 0;
        {
            auto waiting = indegree;
            const auto release = [&](std::size_t to) {
                if (--waiting[to] == 0) ready.push_back(to);
            };
            while (!ready.empty()) {
                const std::size_t id = ready.back();
                ready.pop_back();
                ++seen;
                if (const auto target = midiTargets.find(id); target != midiTargets.end()) release(target->second);
                for (const auto& e : plan.edges)
                    if (e.keyDevice==0 && !e.feedback && e.from == id && e.to < n) release(e.to);
            }
        }
        if (seen != n) {
            plan.cycle = true;
            plan.problems.push_back(
                "the routing has a cycle; " + std::to_string(seen) + " of " +
                std::to_string(n) + " nodes are reachable in order");
        }

        // --- loops through an Audio From (1.31) ------------------------------
        //
        // The realiser joins device keys and drum return sends before any Audio
        // From route, and drops the route that would close a loop. Ops refuse
        // to store one, so they count every edge the realiser joins first. Each
        // track is one point. A key enters the keyed device, which may be the
        // track's instrument, and an Audio From at pre_fx leaves after the last
        // instrument (`Session::tapFor`). Whether a device plays notes is known
        // only once it is loaded, so a key counts as entering the whole track,
        // and every tap as leaving it. A send or a key also leaves its track
        // whatever its tap. This may refuse a route the realiser would keep (a
        // track that keys an effect after another track's instrument and hears
        // that track at pre_fx), never the other way round.
        std::vector<std::pair<std::size_t, std::size_t>> inputs;
        for (const auto& [receiver, input] : plan.trackInputs) {
            const auto from = byId.find(input.sourceTrack);
            const auto to = byId.find(receiver);
            if (from != byId.end() && to != byId.end()) inputs.emplace_back(from->second, to->second);
        }

        // A track is on a counted loop when it shares a strongly connected
        // part with both ends of an Audio From route, or, for `cycle`, lies on
        // a loop of the edges `cycle` counts. Keys alone that go round, with no
        // Audio From in the loop, are left to the realiser as before.
        std::vector<bool> looped(n, false);
        if (!inputs.empty()) {
            std::vector<std::vector<std::size_t>> next(n);
            for (const auto& e : plan.edges)
                if (!e.feedback && e.from < n && e.to < n) next[e.from].push_back(e.to);
            for (const auto& [from, to] : midiTargets) next[from].push_back(to);
            if (!deviceLayout) deviceLayout.emplace(m);
            for (const auto& chain : m.deviceChains) {
                if (!chain.drum || !chain.drum->isReturn || !chain.parentDeviceId) continue;
                const auto owner = deviceLayout->trackOf(*chain.parentDeviceId);
                const auto from = owner ? byId.find(*owner) : byId.end();
                if (from == byId.end()) continue;
                for (const auto& send : chain.drumSends) {
                    const auto to = send.returnTrack ? byId.find(*send.returnTrack) : byId.end();
                    if (to != byId.end() && plan.nodes[to->second].kind == PlannedKind::Return)
                        next[from->second].push_back(to->second);
                }
            }
            for (const auto& [from, to] : inputs) next[from].push_back(to);
            const auto part = stronglyConnected(next);
            std::vector<bool> counted(n, false);
            for (const auto& [from, to] : inputs)
                if (part[from] == part[to]) counted[part[to]] = true;
            for (std::size_t i = 0; i < n; ++i)
                if (counted[part[i]]) looped[i] = true;
        }
        if (plan.cycle) {
            std::vector<std::vector<std::size_t>> plain(n);
            for (const auto& e : plan.edges)
                if (e.keyDevice == 0 && !e.feedback && e.from < n && e.to < n) plain[e.from].push_back(e.to);
            for (const auto& [from, to] : midiTargets) plain[from].push_back(to);
            const auto part = stronglyConnected(plain);
            std::vector<std::size_t> size(n, 0);
            for (std::size_t i = 0; i < n; ++i) ++size[part[i]];
            for (std::size_t i = 0; i < n; ++i)
                if (size[part[i]] > 1 || std::ranges::find(plain[i], i) != plain[i].end()) looped[i] = true;
        }
        for (std::size_t i = 0; i < n; ++i)
            if (looped[i]) plan.loopTracks.push_back(plan.nodes[i].trackId);
        std::ranges::sort(plan.loopTracks);
        plan.cycleWithInputs = !plan.loopTracks.empty();
    }

    return plan;
}

bool addsLoopTrack(std::span<const std::int64_t> before, const GraphPlan& after) {
    return std::ranges::any_of(after.loopTracks, [&](std::int64_t track) {
        return std::ranges::find(before, track) == before.end();
    });
}

}  // namespace adi::engine
