// SPDX-License-Identifier: GPL-3.0-or-later
//
// See device_host.hpp for why the coalescer lives here and not in the graph.

#include "juce/device_host.hpp"

#include <utility>

namespace adi::device {

DeviceHost::DeviceHost() = default;

DeviceHost::~DeviceHost() {
    if (offlineTeardown_) offlineTeardown_->devices_.swap(devices_);
}

void DeviceHost::attachGraph(engine::Graph& g) noexcept { coalescer_.attach(g); }

DeviceNode& DeviceHost::add(std::unique_ptr<DeviceInstance> dev, std::string name,
                            std::int64_t trackId) {
    Placed p;
    p.device = std::move(dev);
    DeviceInstance* inst = p.device.get();
    p.node = std::make_unique<DeviceNode>(*inst);
    p.trackId = trackId;
    devices_.push_back(std::move(p));

    // Registered through the CONTRACT, not by asking what format this is.
    // The first version of this dynamic_cast'd to Vst3Device, which is a
    // format-agnostic host sniffing for a format -- ADR-0052 decision 4's
    // exact failure. The compiler caught it: the cast needs a JUCE header in
    // a file that has none.
    //
    // A VST3 returns a real epoch here because JUCE's audioProcessorChanged
    // carries a flag word and the device itself sees it. A CLAP device
    // returns 0 and reports through its host glue instead, because
    // clap_host_latency.changed is a HOST callback (ADR-0084) -- which is
    // why watchClapGlue exists and why this registers nothing for one.
    // EVERY device, unconditionally. One that never reports keeps returning
    // 0, the coalescer sees no change and does nothing -- which costs one
    // lambda call per poll and removes the last reason to ask what format
    // this is.
    // THREE sources per device, all through the contract, none of them
    // asking what format this is (ADR-0052 d4). ADR-0179 gave the contract
    // `shapeEpoch` and `restartEpoch` beside `latencyEpoch` precisely so this
    // could stay format-agnostic: a CLAP device answers from its own glue, a
    // VST3 answers 0 for the two it does not report, and a device that never
    // reports keeps returning 0 and costs one lambda call per poll.
    //
    // ADR-0084's split is what makes three rather than one: a latency change
    // is a tap move, a shape change is a different graph, and a restart with
    // no stated cause is treated as the second, because the conservative
    // answer is the one that cannot corrupt.
    coalescer_.addSource(name + " latency", [inst] { return inst->latencyEpoch(); },
                         engine::LatencyCoalescer::Kind::Latency);
    coalescer_.addSource(name + " ports", [inst] { return inst->shapeEpoch(); },
                         engine::LatencyCoalescer::Kind::Shape);
    coalescer_.addSource(std::move(name) + " bare", [inst] { return inst->restartEpoch(); },
                         engine::LatencyCoalescer::Kind::Shape);

    return *devices_.back().node;
}

std::vector<engine::Node*> DeviceHost::chainFor(std::int64_t trackId) const {
    std::vector<engine::Node*> chain;
    if (trackId == 0) return chain;  // unplaced never reaches a graph
    for (const auto& p : devices_)
        if (p.trackId == trackId) chain.push_back(p.node.get());
    return chain;
}

engine::DeviceChainFn DeviceHost::chainSupplier() noexcept {
    return [this](std::int64_t trackId) { return chainFor(trackId); };
}

void DeviceHost::attachHost(engine::GraphHost& host, RebuildSpec spec) {
    host_ = &host;
    spec_ = std::move(spec);
    coalescer_.attach(host);
}

bool DeviceHost::rebuildNow(const std::function<bool()>& publishGuard) {
    lastError_.clear();
    if (host_ == nullptr) { lastError_ = "no host attached"; return false; }
    if (!spec_.model)     { lastError_ = "no model supplier"; return false; }

    const rows::Model* model = spec_.model();
    if (model == nullptr) { lastError_ = "no model"; return false; }
    return rebuildModel(*model, spec_.nodePreparation, publishGuard);
}

bool DeviceHost::publishDeviceKeys(const rows::Model& model, std::function<const rows::Model*()> current) {
    if (!rebuildModel(model, engine::NodePreparePolicy::PreservePrepared)) return false;
    spec_.model = std::move(current);
    return true;
}

bool DeviceHost::publishSources(const rows::Model& model, engine::SourceFn sources) {
    spec_.sourcesFor.swap(sources);
    try {
        if (rebuildModel(model, engine::NodePreparePolicy::PreservePrepared)) return true;
    } catch (...) {
        spec_.sourcesFor.swap(sources);
        throw;
    }
    spec_.sourcesFor.swap(sources);
    return false;
}

bool DeviceHost::rebuildModel(const rows::Model& model, engine::NodePreparePolicy preparation,
                              const std::function<bool()>& publishGuard) {
    lastError_.clear();
    if (!host_) { lastError_ = "no host attached"; return false; }
    engine::RealizeOptions opts;
    opts.monitors=spec_.monitors;
    opts.physicalOutputs = spec_.physicalOutputs;
    opts.channels = spec_.channels;
    opts.devicesFor = spec_.devicesFor ? spec_.devicesFor : chainSupplier();
    opts.rackFor = spec_.rackFor;
    opts.sourcesFor = spec_.sourcesFor;
    opts.trackInputMonitorFor = spec_.trackInputMonitorFor;
    opts.tapFor = spec_.tapFor;
    opts.keyTapFor = spec_.keyTapFor;
    opts.keyDeviceFor = spec_.keyDeviceFor;
    opts.sendFor = spec_.sendFor;
    opts.drumSendFor = spec_.drumSendFor;
    opts.sendTailFor = spec_.sendTailFor;
    opts.feedbackFor = spec_.feedbackFor;
    opts.eventSourceFor = spec_.eventSourceFor;
    opts.fixedLatencyFor = spec_.fixedLatencyFor;

    auto ready = host_->prepare(model, opts, spec_.sampleRate, spec_.maxFrames, spec_.transformPlan,
                               spec_.transportState, preparation);
    if (ready.graph && publishGuard && !publishGuard()) {
        lastError_ = "external tempo preparation became stale before graph publication";
        return false;
    }
    if (ready.graph && spec_.syncAutomationIndications) spec_.syncAutomationIndications();
    if (!ready.graph || !host_->publish(*ready.graph)) {
        lastError_ = host_->error();
        return false;
    }
    return true;
}

void DeviceHost::watchClapGlue(ClapHostGlue& glue, std::string name) {
    glues_.push_back(&glue);

    // ADR-0084's three cases, with ADR-0085's two Kinds. The split is the
    // whole point: a latency change is a tap move, a shape change is a
    // different graph, and a restart nobody explained is treated as the
    // second because the conservative answer is the one that cannot corrupt.
    coalescer_.addSource(name + " latency", [&glue] { return glue.latencyChanges(); },
                         engine::LatencyCoalescer::Kind::Latency);
    coalescer_.addSource(name + " ports", [&glue] { return glue.portChanges(); },
                         engine::LatencyCoalescer::Kind::Shape);
    coalescer_.addSource(name + " bare", [&glue] { return glue.unexplainedRestarts(); },
                         engine::LatencyCoalescer::Kind::Shape);
}

void DeviceHost::dispatchPluginCallbacks() {
    // EVERY DEVICE, through the contract (ADR-0179). This used to walk a list
    // of host-wide glues that `watchClapGlue` filled -- and once the glue
    // became per-instance, nothing filled that list, so a CLAP plugin's
    // deferred work stopped being run at all. Nothing reported it: a plugin
    // that never gets `on_main_thread` just quietly does less.
    for (auto& p : devices_)
        if (p.device != nullptr) p.device->pumpMainThread();

    // The legacy list, still fed by `watchClapGlue` for a glue that has no
    // device (tests, and a probe driving one by hand).
    for (auto* g : glues_)
        if (g != nullptr) g->dispatchMainThread();
}

bool DeviceHost::tick(std::int64_t nowMs) {
    // Callbacks first. A plugin that deferred work may well be deferring the
    // thing that then reports a latency change, and running the coalescer
    // first would poll before that work had happened -- costing a whole
    // quiet period for no reason.
    dispatchPluginCallbacks();
    const bool retapped = coalescer_.poll(nowMs);

    if (host_ != nullptr) {
        if (coalescer_.rebuildNeeded()) {
            // CLEARED BEFORE THE ATTEMPT, AND NOT RE-RAISED ON FAILURE.
            //
            // The flag means "a report asked for a rebuild", not "the graph
            // is wrong". Leaving it raised when the rebuild fails turns one
            // unrealisable model into a rebuild attempt every tick -- fifty
            // full plan-realise-prepare cycles a second on the message
            // thread, for a model that will refuse identically every time.
            //
            // The cost of clearing is real and is stated rather than hidden:
            // a failed rebuild leaves the graph stale against a plugin whose
            // ports moved, and nothing retries until the NEXT report. What
            // makes that survivable is that the failure is not silent --
            // `stats().rebuildsFailed` counts it and `lastRebuildError()`
            // names it, which is what a UI surfaces. ADR-0090.
            coalescer_.clearRebuildNeeded();
            if (rebuildNow()) ++stats_.rebuilds;
            else              ++stats_.rebuildsFailed;
        }

        // AFTER the rebuild, not before. A graph retired on this tick cannot
        // be freed on this tick -- the audio thread has not moved past it
        // yet -- so this collects the one retired on an EARLIER tick. Doing
        // it before the rebuild would simply delay every reclamation by one
        // tick for no gain.
        host_->collect();
    }
    return retapped;
}

}  // namespace adi::device
