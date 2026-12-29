// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/engine/session.hpp"
#include "adi/panel.hpp"
#include <functional>
#include <map>
#include <memory>
#include <array>
#include <optional>
#include <set>
#include <string>
namespace adi::dsp { struct MultibandMonitor; }
namespace adi::device { struct VocoderMeters; }
namespace adi::engine {
class ParamOps;
}
namespace adi::ui {
struct ParameterGroupMetadata {
    std::string groupId, groupName;
    bool groupEnableControl = false;
    std::int32_t bandIndex = -1;
    std::string sectionId{}, sectionName{};
    bool operator==(const ParameterGroupMetadata &) const = default;
};
struct ParameterMetadata {
    std::vector<panel::Declared> declared;
    std::map<std::string, double> defaults;
    std::map<std::string, ParameterGroupMetadata> groups;
};
struct DeviceKeyChoice {
    std::optional<std::int64_t> source;
    std::string tap="post_mixer",name;
    bool current=false;
    std::uint64_t generation=0; // owner snapshot when this menu choice was built
};
struct PluginParameterTouch {
    std::string parameter;
    std::uint64_t sequence = 0;
    bool operator==(const PluginParameterTouch &) const = default;
};
enum class DeviceCompare { Switch, Copy };
struct DevicePanelData {
    struct RackChainActivity {
        std::int64_t id = 0;
        std::string name;
        std::shared_ptr<const engine::RackActivity> activity;
        bool operator==(const RackChainActivity&) const = default;
    };
    bool rack = false;
    std::vector<RackChainActivity> chains;
    bool bankB = false;
    // A rack's devices belong to its chains, never to the enclosing track's serial list.
    struct RackChain {
        std::int64_t id = 0;
        std::string name;
        std::vector<DevicePanelData> devices;
        std::shared_ptr<const engine::RackActivity> activity{};
        bool isReturn = false;
        std::vector<rows::DrumSend> sends{};
    };
    std::vector<RackChain> rackChains;
    std::int64_t id = 0, track = 0;
    // The track's device chain holding it (`device_chains.id`): where a paste in front of it goes.
    std::int64_t chain = 0;
    // A monotonic instance stamp, never derived from a display name or memory address.
    // Reusing a numeric device row for a new runtime invalidates retained surface targets.
    std::uint64_t instance = 0;
    engine::DeviceRuntimeToken runtime;
    std::shared_ptr<dsp::MultibandMonitor> multibandMonitor{};
    std::shared_ptr<const device::VocoderMeters> vocoderMeters{};
    bool available = false;
    std::int32_t latency = 0;
    std::int32_t sidechainChannels = 0;
    std::string name;
    bool enabled = true; // saved manual switch
    bool activatorAvailable = false;
    std::optional<bool> playingEnabled{}; // observed host Activator, when an envelope plays
    [[nodiscard]] bool enabledNow() const noexcept { return playingEnabled.value_or(enabled); }
    // Whether it plays notes as sound: a plug-in of the instrument subtype (`plugin_refs.subtype`).
    // A MIDI track holding one has an audio mixer, as Live's.
    bool instrument = false;
    // Whether it is a plug-in (a `plugin_refs` row of a plug-in format, not ADI's own built-ins),
    // which has a window of its own (manual 23.3).
    bool plugin = false;
    // Its plug-in reference's uid ("" for none): a built-in's panel draws its own parts by it.
    std::string uid;
    // Its plug-in reference's format ("vst3", "clap", "internal"; "" for none): what names its
    // parameters' automation lanes (`engine::automationParamRef`).
    std::string format;
    // How it receives per-note expression (`device_expression_routes.route`: "note_expression",
    // "mpe_midi", "plain"; "" is Auto, the plug-in's own declaration), chosen in its menu (SC-325).
    std::string route;
    std::optional<engine::MpeOutputZone> mpeZone{};
    // The sidechain routes into it, each source named as its track's header shows it: the strip reads its
    // Sidechain Input and Tap again when one of them changes.
    struct KeyRoute {
        std::int64_t id = 0;
        std::string sourceKind;
        std::int64_t source = 0;
        std::string tap;
        bool enabled = true;
        double gainDb = 0.0;
        std::string name;
        bool operator==(const KeyRoute &) const = default;
    };
    std::vector<KeyRoute> keyRoutes{};
    bool sidechainListen = false;
    panel::Resolved resolved;
    std::optional<std::array<std::string, 2>> axes; // present on hosted devices in the staged format
    std::vector<panel::Declared> declared;
    std::vector<panel::Record> records;
    // Each parameter's default, normalised, as the plug-in declares it (`ParamDescriptor::
    // defaultValue`): where Live's Return to Default (manual 41.6) takes a control.
    std::map<std::string, double> defaults;
    // Keyed by stable parameter id, copied from the live descriptor, not inferred from names.
    std::map<std::string, ParameterGroupMetadata> parameterGroups{};
    // Native descriptors are immutable for an exact runtime. Publications share
    // these tables and unchanged records instead of copying every band each tick.
    std::shared_ptr<const ParameterMetadata> metadata;
    std::shared_ptr<const std::vector<panel::Record>> cachedRecords;
    const auto &declarations() const noexcept { return metadata ? metadata->declared : declared; }
    const auto &defaultValues() const noexcept { return metadata ? metadata->defaults : defaults; }
    const auto &groups() const noexcept { return metadata ? metadata->groups : parameterGroups; }
    const auto &parameters() const noexcept { return cachedRecords ? *cachedRecords : records; }
    // Copied nonfatal runtime status; availability and editing remain independent.
    std::string processingIssue{};
    std::string loadIssue{}; // why a plug-in is a placeholder
    // Latest user touch in this instance's own plug-in window, available even without panel demand.
    std::optional<PluginParameterTouch> pluginTouch{};
    // Recent touches in capture order, shared by all the surfaces that show this instance.
    std::shared_ptr<const std::vector<PluginParameterTouch>> recentPluginTouches{};
};
using ParameterPublication = std::vector<DevicePanelData>;
// Live nested devices have the same instance guard as their top-level siblings.
// The caller holds the publication while using the returned panel.
inline const DevicePanelData *publishedDevice(const ParameterPublication &list, std::int64_t id, std::uint64_t stamp) {
    for (const auto &entry : list) {
        if (entry.id == id && entry.instance == stamp) return &entry;
        for (const auto &branch : entry.rackChains)
            if (const auto *match = publishedDevice(branch.devices, id, stamp)) return match;
    }
    return nullptr;
}
// A device by its row alone, at any depth: on its track, in any chain of a rack or a rack inside one.
// What addresses a device by id (a MIDI mapping, an automation lane) keeps it wherever it is moved.
inline const DevicePanelData *publishedDevice(const ParameterPublication &list, std::int64_t id) {
    for (const auto &entry : list) {
        if (entry.id == id) return &entry;
        for (const auto &branch : entry.rackChains)
            if (const auto *match = publishedDevice(branch.devices, id)) return match;
    }
    return nullptr;
}
// One document-owned message-thread publication, shared by every window/surface.
class ParameterFeed {
  public:
    ParameterFeed() = default;
    std::function<bool(std::int64_t)> comparingB;
    // A track's name as its header shows it; asked once for a key source at each model revision.
    std::function<std::string(std::int64_t)> trackName;
    explicit ParameterFeed(const engine::ParamOps &parameterOps) : parameterOps_(&parameterOps) {}
    void publish(engine::Session &, std::uint64_t modelRevision);
    // Read declarations and defaults for an explicit lane chooser on one
    // track. This does not subscribe to live parameter values. A rack is listed only for the
    // devices its chains hold, and has no parameters of its own.
    std::shared_ptr<const ParameterPublication> describeForAutomation(engine::Session &, std::int64_t track) const;
    // Each surface owns its demand. Releasing one must not silence another.
    // Empty demand removes the consumer; identity/mixer rows remain published.
    bool setDemand(const void *consumer, std::vector<std::int64_t> devices);
    std::shared_ptr<const ParameterPublication> current() const noexcept { return current_; }
    void touched(std::int64_t id, const std::string &param) {
        touched_[{id, param}] = panel::Source::Mouse;
    }

  private:
    const engine::ParamOps *parameterOps_ = nullptr;
    struct Identity {
        engine::DeviceRuntimeToken runtime;
        std::optional<std::int64_t> pluginRef;
        std::string uid;
        std::uint64_t stamp = 0;
        std::uint64_t seen = 0;
        std::uint64_t touchSequence = 0;
        std::optional<PluginParameterTouch> latestTouch;
        std::shared_ptr<const std::vector<PluginParameterTouch>> recentTouches;
    };
    std::map<std::int64_t, Identity> identities_;
    struct NativeCache {
        std::uint64_t instance = 0;
        std::int32_t parameterCount = 0;
        bool available = false;
        std::vector<device::ParamDescriptor> descriptors;
        std::vector<std::optional<std::string>> automationRefs;
        std::shared_ptr<const ParameterMetadata> metadata;
        std::shared_ptr<const std::vector<panel::Record>> records;
    };
    std::map<std::int64_t, NativeCache> native_;
    // Any other demanded device's declarations, defaults and groups, shared between publications and
    // rebuilt only when its descriptors change. Rebuilt every 20 ms tick, a plug-in with hundreds of
    // parameters (the VST3 Surge XT) took the whole message thread and the window stopped answering
    // (walk-A A31).
    struct TableCache {
        std::uint64_t instance = 0;
        bool available = false;
        std::int32_t parameterCount = 0;
        std::vector<device::ParamDescriptor> descriptors; // the non-null ones, in order
        std::shared_ptr<const ParameterMetadata> metadata;
    };
    std::map<std::int64_t, TableCache> tables_;
    std::map<const void *, std::vector<std::int64_t>> demands_;
    std::set<std::int64_t> demanded_;
    std::map<std::pair<std::int64_t, std::string>, double> saved_;
    std::optional<std::uint64_t> savedRevision_;
    std::map<std::int64_t, std::string> keyNames_;
    std::optional<std::uint64_t> keyNamesRevision_;
    std::uint64_t nextIdentity_ = 0;
    std::uint64_t publication_ = 0;
    std::map<std::pair<std::int64_t, std::string>, panel::Source> touched_;
    std::shared_ptr<const ParameterPublication> current_ = std::make_shared<ParameterPublication>();
};
} // namespace adi::ui
