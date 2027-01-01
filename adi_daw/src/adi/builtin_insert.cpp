// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/builtin_catalog.hpp"
#include "adi/drum_pad.hpp"
#include "adi/rack_presets.hpp"
#include "adi/engine/mpe_output.hpp"
#include "adi/midi_output_route.hpp"
#include "adi/mix_functions.hpp"
#include "adi/op_transaction_resources.hpp"
#include "adi/row_ids.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <map>
#include <tuple>
#include <set>
#include <stdexcept>
#include <utility>
namespace adi {
namespace {
std::int64_t chainOwner(const SQLite::Database& db, std::int64_t chain,
                       const std::set<std::int64_t>* moving = nullptr) {
    std::set<std::int64_t> seen;
    for (;;) {
        if (!seen.insert(chain).second) throw std::runtime_error("destination rack contains a cycle");
        SQLite::Statement row(db, "SELECT track_id,parent_device_id FROM device_chains WHERE id=?");
        row.bind(1, chain);
        if (!row.executeStep()) throw std::runtime_error("destination chain is missing");
        if (!row.getColumn(0).isNull()) return row.getColumn(0).getInt64();
        if (row.getColumn(1).isNull()) throw std::runtime_error("destination chain has no owner");
        const auto parentDevice = row.getColumn(1).getInt64();
        if (moving && moving->contains(parentDevice))
            throw std::runtime_error("A rack cannot be moved into one of its own chains.");
        SQLite::Statement parent(db, "SELECT chain_id FROM devices WHERE id=?");
        parent.bind(1, parentDevice);
        if (!parent.executeStep()) throw std::runtime_error("destination rack owner is missing");
        chain = parent.getColumn(0).getInt64();
    }
}
}
namespace detail {
std::int64_t deviceChainOwner(const SQLite::Database& db, std::int64_t chain) {
    return chainOwner(db, chain);
}
void requireDeviceInsertTrack(const SQLite::Database& db, std::int64_t track, DeviceRole role,
                              std::string_view deviceName) {
    SQLite::Statement target(db, "SELECT kind FROM tracks WHERE id=?");
    target.bind(1, track);
    if (!target.executeStep()) throw std::runtime_error("destination track is missing");
    const auto kind = target.getColumn(0).getString();
    if (kind == "vca") throw std::runtime_error("devices cannot be inserted on a VCA track");
    if (role == DeviceRole::AudioEffect || kind == "midi" || kind == "instrument") return;
    if (role == DeviceRole::Instrument)
        throw std::runtime_error(std::string(deviceName) + " is an instrument: load it onto a MIDI track");
    throw std::runtime_error(std::string(deviceName) + " is a MIDI effect: load it onto a MIDI track");
}
void requireDeviceChainRole(const SQLite::Database& db, std::int64_t chain, DeviceRole role) {
    SQLite::Statement ancestors(db,
        "WITH RECURSIVE tree(chain_id,rack_id,rack_kind) AS ("
        " SELECT c.id,d.id,d.rack_kind FROM device_chains c"
        " JOIN devices d ON d.id=c.parent_device_id WHERE c.id=?"
        " UNION"
        " SELECT parent.id,d.id,d.rack_kind FROM tree t"
        " JOIN devices cur ON cur.id=t.rack_id"
        " JOIN device_chains parent ON parent.id=cur.chain_id"
        " JOIN devices d ON d.id=parent.parent_device_id)"
        " SELECT rack_kind FROM tree WHERE rack_kind IS NOT NULL");
    ancestors.bind(1, chain);
    while (ancestors.executeStep()) {
        const auto kind = ancestors.getColumn(0).getString();
        if (kind == "midi_effect" && role != DeviceRole::MidiEffect)
            throw std::runtime_error("Only MIDI effects can go inside a MIDI Effect Rack.");
        if (kind == "audio_effect" && role != DeviceRole::AudioEffect)
            throw std::runtime_error("Only audio effects can go inside an Audio Effect Rack.");
    }
    if (role != DeviceRole::AudioEffect && db.tableExists("rack_drum_chains")) {
        SQLite::Statement drumReturn(db,
            "WITH RECURSIVE chains(id) AS ("
            " SELECT ?1"
            " UNION"
            " SELECT cur.chain_id FROM chains ch"
            " JOIN device_chains dc ON dc.id=ch.id"
            " JOIN devices cur ON cur.id=dc.parent_device_id)"
            " SELECT 1 FROM chains ch JOIN rack_drum_chains m ON m.chain_id=ch.id"
            " WHERE m.is_return=1 LIMIT 1");
        drumReturn.bind(1, chain);
        if (drumReturn.executeStep())
            throw std::runtime_error("Only audio effects belong on a drum return.");
    }
}
DeviceRole deviceRole(std::string_view subtype) noexcept {
    if (subtype == "midi_effect") return DeviceRole::MidiEffect;
    if (subtype == "instrument" || subtype == "drum") return DeviceRole::Instrument;
    return DeviceRole::AudioEffect;
}
std::vector<ChainDevice> deviceChainOrder(const SQLite::Database& db, std::int64_t chain) {
    std::vector<ChainDevice> order;
    SQLite::Statement devices(db, "SELECT devices.id,devices.ord,"
        "COALESCE(NULLIF(plugin_refs.subtype,''),devices.rack_kind,''),devices.is_rack "
        "FROM devices LEFT JOIN plugin_refs ON plugin_refs.id=devices.plugin_ref_id "
        "WHERE devices.chain_id=? ORDER BY devices.ord,devices.id");
    devices.bind(1, chain);
    while (devices.executeStep())
        order.push_back({devices.getColumn(0).getInt64(), devices.getColumn(1).getInt64(),
                         deviceRole(devices.getColumn(2).getString()), devices.getColumn(3).getInt() != 0});
    return order;
}
std::size_t deviceInsertPosition(std::span<const ChainDevice> devices, DeviceRole kind, std::size_t requested) {
    std::size_t firstNonMidi = devices.size(), firstAudio = devices.size();
    std::size_t afterMidi = 0, afterNonAudio = 0;
    for (std::size_t i = 0; i < devices.size(); ++i) {
        if (devices[i].role == DeviceRole::MidiEffect) afterMidi = i + 1;
        else firstNonMidi = std::min(firstNonMidi, i);
        if (devices[i].role == DeviceRole::AudioEffect) firstAudio = std::min(firstAudio, i);
        else afterNonAudio = i + 1;
    }
    if (kind == DeviceRole::MidiEffect) return std::min(requested, firstNonMidi);
    if (kind == DeviceRole::AudioEffect) return std::max(requested, afterNonAudio);
    if (afterMidi > firstAudio) throw std::runtime_error("no instrument position between MIDI and audio effects");
    return std::clamp(requested, afterMidi, firstAudio);
}
}
namespace {
std::int64_t integer(const Payload& value){return detail::signedInteger(value);}
// Live 12 Mixing §18.1 describes first-instrument arming under Exclusive Arm. The R16 observation
// will confirm what happens to the previously armed track in the same gesture.
constexpr bool kAutoArmFirstInstrumentWithExclusiveArm = true;

bool midiTrackNeedsFirstInstrument(SQLite::Database& db, std::int64_t track) {
    SQLite::Statement eligible(db, "SELECT 1 FROM tracks t WHERE t.id=? AND t.kind IN ('midi','instrument') "
        "AND NOT EXISTS (SELECT 1 FROM device_chains c JOIN devices d ON d.chain_id=c.id "
        "LEFT JOIN plugin_refs p ON p.id=d.plugin_ref_id WHERE c.track_id=t.id "
        "AND COALESCE(NULLIF(p.subtype,''),d.rack_kind,'') IN ('instrument','drum'))");
    eligible.bind(1, track);
    return eligible.executeStep();
}
std::string editableTrackKind(SQLite::Database& db, std::int64_t track, std::string_view action = "moved") {
    std::set<std::int64_t> seen;
    std::string kind;
    for (auto current = track;;) {
        if (!seen.insert(current).second)
            throw std::runtime_error("The track's group hierarchy contains a cycle.");
        SQLite::Statement row(db, "SELECT kind,frozen,locked,parent_id FROM tracks WHERE id=?");
        row.bind(1, current);
        if (!row.executeStep()) throw std::runtime_error("A track for the device edit is missing.");
        if (row.getColumn(1).getInt() != 0 || row.getColumn(2).getInt() != 0)
            throw std::runtime_error("Devices cannot be " + std::string(action) + " on a frozen or locked track.");
        if (current == track) kind = row.getColumn(0).getString();
        const auto parent = row.getColumn(3);
        if (parent.isNull()) return kind;
        current = parent.getInt64();
    }
}

std::string identity(SQLite::Database& db) {
    SQLite::Statement query(db,"PRAGMA database_list");
    while(query.executeStep())if(query.getColumn(1).getString()=="main")return query.getColumn(2).getString();
    throw std::runtime_error("device editing needs a project");
}
Payload referenceRow(SQLite::Database& db,const Payload& values) {
    SQLite::Statement ddl(db,"SELECT sql FROM sqlite_master WHERE type='table' AND name='plugin_refs'");
    if(!ddl.executeStep())throw std::runtime_error("plug-in reference schema is missing");
    SQLite::Database scratch(":memory:",SQLite::OPEN_READWRITE|SQLite::OPEN_CREATE);scratch.exec(ddl.getColumn(0).getString());
    detail::restoreRow(scratch,"plugin_refs",values);
    return *detail::captureRow(scratch,"plugin_refs","id",integer(values.at("id")));
}
// ADR-0287: the marker follows the ref, including replay and the inverse, not the device count.
const BuiltinInfo* versionedRef(SQLite::Database& db, std::int64_t id) {
    SQLite::Statement ref(db, "SELECT uid FROM plugin_refs WHERE id=? AND format='internal' AND version='2'");
    ref.bind(1, id);
    if (!ref.executeStep()) return nullptr;
    const auto* info = findBuiltin(ref.getColumn(0).getString());
    return info && info->parameterVersion == "2" ? info : nullptr;
}
bool registerApply(OpContext& context,const Payload& payload,std::string& error) {
    try {
        if(integer(payload.at("row").at("id"))!=integer(payload.at("id")))throw std::runtime_error("plug-in reference identity differs");
        detail::restoreRow(context.db,"plugin_refs",payload.at("row"));
        if (const auto* info = versionedRef(context.db, integer(payload.at("id")))) {
            SQLite::Statement mark(context.db, "INSERT OR IGNORE INTO extensions(ns,key,criticality) "
                                               "VALUES(?,'parameter_version','essential')");
            mark.bind(1, std::string(info->uid));
            mark.exec();
        }
        return true;
    } catch(const std::exception& exception){error=exception.what();return false;}
}
bool registerInverse(OpContext&,const Payload& payload,Payload& inverse,std::string&) {
    inverse={{"id",payload.at("id")}};return true;
}
bool unregisterApply(OpContext& context,const Payload& payload,std::string& error) {
    try {
        const auto id = integer(payload.at("id"));
        const auto* info = versionedRef(context.db, id);
        SQLite::Statement erase(context.db,"DELETE FROM plugin_refs WHERE id=?");erase.bind(1,id);
        if(erase.exec()!=1)throw std::runtime_error("plug-in reference is missing");
        if (info) {
            SQLite::Statement unmark(context.db, "DELETE FROM extensions WHERE ns=? AND key='parameter_version' "
                                                  "AND scope_kind='project' AND scope_id IS NULL");
            unmark.bind(1, std::string(info->uid));
            unmark.exec();
        }
        return true;
    } catch(const std::exception& exception){error=exception.what();return false;}
}
bool unregisterInverse(OpContext& context,const Payload& payload,Payload& inverse,std::string& error) {
    try {
        const auto value=detail::captureRow(context.db,"plugin_refs","id",integer(payload.at("id")));
        if(!value)throw std::runtime_error("plug-in reference is missing");
        inverse={{"id",payload.at("id")},{"row",*value}};return true;
    }catch(const std::exception& exception){error=exception.what();return false;}
}
constexpr std::array<Field,2> addFields={{{"id",FieldType::Int},{"row",FieldType::Object}}};
constexpr std::array<Field,1> removeFields={{{"id",FieldType::Int}}};
const std::array<OpDescriptor,2> ops={{
 {"pluginRef.register","Register a captured plug-in reference",Scope::Edit,EngineImpact::None,addFields,false,false,registerApply,registerInverse,"pluginRef.unregister"},
 {"pluginRef.unregister","Remove an unused plug-in reference",Scope::Edit,EngineImpact::None,removeFields,false,false,unregisterApply,unregisterInverse,"pluginRef.register"}
}};
}
std::span<const OpDescriptor> builtinReferenceOps(){return ops;}
static Payload registrationRow(SQLite::Database &db, std::int64_t id, const rows::PluginRef &ref) {
    return referenceRow(db, {{"id", id}, {"format", ref.format}, {"uid", ref.uid}, {"vendor", ref.vendor},
        {"name", ref.name}, {"version", ref.version}, {"subtype", ref.subtype}, {"path_hint", ref.pathHint},
        {"is_shell", ref.isShell ? 1 : 0}, {"shell_id", ref.shellId ? Payload(*ref.shellId) : Payload(nullptr)}});
}
// DF-E129: only the next insertion can retire an unused legacy Utility
// reference. Keep its identity and all the other captured columns. The
// existing registration pair owns the marker and reverses in the same edit.
static void upgradeUnusedUtility(SQLite::Database &db, const rows::PluginRef &ref, std::int64_t id, const auto &append) {
    if (ref.format != "internal" || ref.uid != "org.adidaw.builtin.utility" || ref.version != "2")
        return;
    SQLite::Statement unused(db, "SELECT 1 FROM plugin_refs WHERE id=? AND version IN ('','1') "
                                 "AND NOT EXISTS (SELECT 1 FROM devices WHERE plugin_ref_id=plugin_refs.id)");
    unused.bind(1, id);
    if (!unused.executeStep())
        return;
    auto row = detail::captureRow(db, "plugin_refs", "id", id);
    if (!row)
        throw std::runtime_error("The Utility reference is missing.");
    (*row)["version"] = ref.version;
    append("pluginRef.unregister", {{"id", id}}, "plugin", id);
    append("pluginRef.register", {{"id", id}, {"row", std::move(*row)}}, "plugin", id);
}
static PreparedBuiltinInsert prepareInsert(Store& store,const rows::PluginRef& ref,std::int64_t track,
    std::optional<std::int64_t> before,std::int64_t retainedDeviceId,std::span<const OpRequest> newTrack,bool exclusiveArm,
    const PluginInsertOptions* plugin = nullptr, std::optional<std::int64_t> replace = {},
    std::optional<std::int64_t> padChain = {}, std::string_view rackKind = {}) {
    PreparedBuiltinInsert result;
    try {
        if(store.readOnly())throw std::runtime_error("project is read-only");
        auto& db=store.db();RowIds ids(db);std::optional<SQLite::Transaction> read;
        if(sqlite3_get_autocommit(db.getHandle())!=0)read.emplace(db,SQLite::TransactionBehavior::DEFERRED);
        result.sourceFile=identity(db);result.options.expectHead.emplace(OpJournal(store).headSeq());
        SQLite::Statement reference(db,"SELECT id,subtype FROM plugin_refs WHERE format=? AND uid=? AND shell_id IS ?");
        reference.bind(1,ref.format);reference.bind(2,ref.uid);
        if(ref.shellId)reference.bind(3,*ref.shellId);else reference.bind(3);
        const bool drumRack = ref.format=="internal" && ref.uid==kDrumRackUid;
        if (drumRack && !db.tableExists("rack_drum_chains"))
            throw std::runtime_error("Drum Racks require song format 1.44.");
        const std::string_view effectiveRackKind = !rackKind.empty() ? rackKind
            : drumRack ? std::string_view("drum")
            : (padChain && ref.format=="internal" && ref.uid==detail::kPadLayersUid) ? std::string_view("instrument")
            : std::string_view{};
        const bool structural = !effectiveRackKind.empty();
        const bool registered = !structural && reference.executeStep();
        // The project's existing reference determines the resulting role.
        const auto insertionRole = detail::deviceRole(replace && registered ? reference.getColumn(1).getString() : ref.subtype);
        if (padChain && registered && !reference.getColumn(1).isNull() &&
            !reference.getColumn(1).getString().empty() && detail::deviceRole(reference.getColumn(1).getString())!=insertionRole)
            throw std::runtime_error("The stored device role differs from this drum drop.");
        // Built-in instruments and Browser plug-in loads can replace an
        // existing instrument. Paste uses the same order without replacement.
        const bool replaceInstrument = plugin ? plugin->replaceInstrument : insertionRole == detail::DeviceRole::Instrument;
        bool enabled = true;
        if (replace) {
            SQLite::Statement target(db, "SELECT d.chain_id,d.is_rack,d.enabled,p.format,p.uid,p.subtype "
                "FROM devices d LEFT JOIN plugin_refs p ON p.id=d.plugin_ref_id WHERE d.id=?");
            target.bind(1, *replace);
            if (!target.executeStep()) throw std::runtime_error("The device to replace is missing.");
            if (target.getColumn(1).getInt() != 0 || target.getColumn(3).isNull() ||
                mix::functionForReference(target.getColumn(3).getString(), target.getColumn(4).getString()))
                throw std::runtime_error("This device cannot be hot-swapped.");
            if (detail::deviceRole(target.getColumn(5).getString()) != insertionRole)
                throw std::runtime_error("Choose a replacement with the same device role.");
            result.chainId = target.getColumn(0).getInt64();
            enabled = target.getColumn(2).getInt() != 0;
            track = detail::deviceChainOwner(db, result.chainId);
            (void)editableTrackKind(db, track, "hot-swapped");
        }
        const std::string label = replace ? "Hot-Swap Device" : "Insert " + ref.name;
        if (newTrack.empty()) {
            detail::requireDeviceInsertTrack(db, track, insertionRole, ref.name);
        } else {
            const auto& create = newTrack.front();
            if (before || create.opType != "track.create" || create.payload.at("id") != track ||
                create.payload.at("kind") != (insertionRole == detail::DeviceRole::AudioEffect ? "audio" : "midi"))
                throw std::runtime_error("The new track does not match the device drop.");
            result.newTrack = track;
            result.requests.assign(newTrack.begin(), newTrack.end());
            for (auto& request : result.requests) request.label = label;
        }
        auto append=[&](const char* type,Payload payload,const char* kind,std::int64_t id) {
            OpRequest request;request.opType=type;request.payload=std::move(payload);request.label=label;
            request.targetKind=kind;request.targetId=id;result.requests.push_back(std::move(request));
        };
        if (!structural) {
            if (registered) {
                result.referenceId = reference.getColumn(0).getInt64();
                upgradeUnusedUtility(db, ref, result.referenceId, append);
            } else {
                result.referenceId=ids.next("plugin_refs");
                auto row = registrationRow(db, result.referenceId, ref);
                append("pluginRef.register",{{"id",result.referenceId},{"row",row}},"plugin",result.referenceId);
            }
        }
        if (padChain) {
            result.chainId = *padChain;
            if (detail::captureRow(db, "device_chains", "id", *padChain) && detail::deviceChainOwner(db, *padChain) != track)
                throw std::runtime_error("The drum pad changed tracks.");
        } else if (!replace && before) {
            SQLite::Statement selected(db,"SELECT chain_id FROM devices WHERE id=?");selected.bind(1,*before);
            if(!selected.executeStep())throw std::runtime_error("selected device is missing");
            result.chainId=selected.getColumn(0).getInt64();
            if (detail::deviceChainOwner(db, result.chainId) != track)
                throw std::runtime_error("selected device belongs to another track");
        } else if (!replace) {
            SQLite::Statement chain(db,"SELECT id FROM device_chains WHERE track_id=? ORDER BY ord,id LIMIT 1");chain.bind(1,track);
            if(chain.executeStep())result.chainId=chain.getColumn(0).getInt64();
            else {
                result.chainId=ids.next("device_chains");
                append("chain.create",{{"id",result.chainId},{"track",track},{"ord",0},{"name","Devices"}},"chain",result.chainId);
            }
        }
        if (!replace) detail::requireDeviceChainRole(db, result.chainId, insertionRole);
        auto order = detail::deviceChainOrder(db, result.chainId);
        if(!std::in_range<std::int64_t>(order.size()))throw std::runtime_error("device order is exhausted");
        const auto anchor = replace ? replace : before;
        auto position = order.size();
        if(anchor)for(std::size_t i=0;i<order.size();++i)if(order[i].id==*anchor){position=i;break;}
        auto replacement = order.end();
        if (replace) {
            if (position == order.size()) throw std::runtime_error("The device to replace left its chain.");
            replacement = order.begin() + static_cast<std::ptrdiff_t>(position);
        } else if (replaceInstrument) {
            if (position < order.size() && order[position].role == detail::DeviceRole::Instrument) {
                replacement = order.begin() + static_cast<std::ptrdiff_t>(position);
            } else {
                for (auto device = order.begin(); device != order.end(); ++device) {
                    if (device->role != detail::DeviceRole::Instrument) continue;
                    if (replacement != order.end())
                        throw std::runtime_error("select which instrument to replace");
                    replacement = device;
                }
            }
        }
        std::optional<std::int64_t> replacementOrd;
        if (replacement != order.end()) {
            // A drop on a specific pad replaces its instrument, including an
            // Alt-drop stack. An ordinary track drop must never erase the kit.
            if (replacement->rack && !padChain)
                throw std::runtime_error("select an instrument inside the rack to replace");
            position = static_cast<std::size_t>(replacement - order.begin());
            // A new ID sorts after all peers at the same ord. Only renumber
            // an exact replacement if that would move it past a tied peer.
            const auto next = std::next(replacement);
            if (replace && (next == order.end() || next->ord != replacement->ord))
                replacementOrd = replacement->ord;
            append("device.remove",{{"id",replacement->id}},"device",replacement->id);
            order.erase(replacement);
        } else {
            position = detail::deviceInsertPosition(order, insertionRole, position);
        }
        if (!replacementOrd) {
            for(std::size_t i=0;i<order.size();++i) {
                const auto index=static_cast<std::int64_t>(i+(i>=position?1u:0u));
                if(order[i].ord!=index)append("device.move",{{"id",order[i].id},{"chain",result.chainId},{"ord",index}},"device",order[i].id);
            }
        }
        ids.reserve("devices",retainedDeviceId);
        result.deviceId=ids.next("devices");
        Payload insert{{"id",result.deviceId},{"chain",result.chainId},
            {"ord",replacementOrd.value_or(static_cast<std::int64_t>(position))},
            {"name",ref.name},{"enabled",enabled},{"rack",structural}};
        if (!structural) insert["ref"] = result.referenceId;
        else insert["rackKind"] = std::string(effectiveRackKind);
        append("device.insert",std::move(insert),"device",result.deviceId);
        if (plugin && plugin->expressionRoute && *plugin->expressionRoute != engine::RouteChoice::Auto)
            append("device.setExpressionRoute",{{"dev",result.deviceId},{"route",engine::routeChoiceName(*plugin->expressionRoute)}},
                   "device",result.deviceId);
        if (kAutoArmFirstInstrumentWithExclusiveArm && exclusiveArm && !replace &&
            insertionRole == detail::DeviceRole::Instrument && (result.newTrack || midiTrackNeedsFirstInstrument(db, track))) {
            SQLite::Statement arms(db, "SELECT id,record_armed FROM tracks WHERE kind IN ('audio','midi','instrument') "
                "AND (id=? OR record_armed<>0) ORDER BY id");
            arms.bind(1, track);
            while (arms.executeStep()) {
                const auto id = arms.getColumn(0).getInt64();
                const bool arm = id == track;
                if (arm != (arms.getColumn(1).getInt() != 0))
                    append("track.setArm", {{"id", id}, {"armed", arm}}, "track", id);
            }
            if (result.newTrack)
                append("track.setArm", {{"id", track}, {"armed", true}}, "track", track);
            append("session.clearTrackArmOverrides",
                   {{"id", track}, {"armed", true}, {"exclusive", true}}, "track", track);
        }
        result.ok=true;
    }catch(const std::exception& exception){result.error=exception.what();}
    return result;
}
static rows::PluginRef builtinReference(const BuiltinInfo &info) {
    rows::PluginRef ref;
    ref.format="internal";ref.uid=info.uid;ref.name=info.name;ref.vendor="ADI";ref.version=info.oldRanges.empty()?info.parameterVersion:"2";
    ref.subtype=info.instrument?"instrument":info.category=="MIDI Effects"?"midi_effect":"effect";
    return ref;
}

static void requireFunctionAbsent(SQLite::Database &db, std::int64_t track, std::string_view uid) {
    SQLite::Statement existing(db, "SELECT d.chain_id FROM devices d JOIN plugin_refs p ON p.id=d.plugin_ref_id "
                                   "WHERE p.format='internal' AND p.uid=?");
    existing.bind(1, std::string(uid));
    while (existing.executeStep())
        if (chainOwner(db, existing.getColumn(0).getInt64()) == track)
            throw std::runtime_error("That function is already present on this channel.");
}

struct PresetReferences {
    std::map<std::tuple<std::string, std::string, std::optional<std::int64_t>>, std::int64_t> ids;
    std::set<mix::Function> functions;
    const preset::MixFunctionAvailable &available;
    std::optional<std::int64_t> existingTrack;
};
static std::vector<std::int64_t> appendPresetDevices(SQLite::Database &db, RowIds &ids, PresetReferences &references,
        std::vector<OpRequest> &requests, std::int64_t chain, std::span<const detail::TrackDeviceSpec> devices,
        std::string_view kind) {
    using detail::ChainDevice;
    using detail::DeviceRole;
    using detail::deviceRole;
    using detail::deviceInsertPosition;
    const auto append = [&](const char *type, Payload payload, const char *target, std::int64_t id) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        request.targetKind = target;
        request.targetId = id;
        requests.push_back(std::move(request));
    };
    std::vector<std::int64_t> added;
    std::vector<ChainDevice> order;
    bool instrument = false;
    for (const auto &device : devices) {
        std::string_view rackKind;
        auto ref = device.ref;
        if (ref.format == "internal") {
            if (ref.shellId) throw std::runtime_error("A built-in preset cannot have a shell ID.");
            if (const auto *info = findBrowserDevice(ref.uid); info && info->available) {
                rackKind = info->rackKind;
                ref = builtinReference(*info);
            } else if (const auto *function = mix::functionForUid(ref.uid); function && references.available) {
                const auto availability = references.available(function->kind);
                if (!availability.ready)
                    throw std::runtime_error(availability.reason.empty() ? "This mix function is unavailable." : availability.reason);
                if (!references.functions.insert(function->kind).second)
                    throw std::runtime_error("A channel can hold only one copy of each native mix function.");
                if (references.existingTrack) requireFunctionAbsent(db, *references.existingTrack, function->uid);
                ref.vendor = "ADI";
                ref.name = function->name;
                ref.version = "1";
                ref.subtype = "effect";
            } else {
                throw std::runtime_error("A built-in device in the preset is unavailable.");
            }
        } else if ((ref.format != "clap" && ref.format != "vst3") || ref.uid.empty() || ref.name.empty()) {
            throw std::runtime_error("Invalid plug-in in the preset.");
        }
        auto &reference = references.ids[{ref.format, ref.uid, ref.shellId}];
        if (rackKind.empty() && !reference) {
            SQLite::Statement existing(db, "SELECT id FROM plugin_refs WHERE format=? AND uid=? AND shell_id IS ?");
            existing.bind(1, ref.format);
            existing.bind(2, ref.uid);
            if (ref.shellId) existing.bind(3, *ref.shellId); else existing.bind(3);
            if (existing.executeStep()) {
                reference = existing.getColumn(0).getInt64();
                upgradeUnusedUtility(db, ref, reference, append);
            } else {
                reference = ids.next("plugin_refs");
                append("pluginRef.register", {{"id", reference}, {"row", registrationRow(db, reference, ref)}},
                       "plugin", reference);
            }
        }
        const auto role = deviceRole(ref.subtype);
        if ((kind == "audio_effect" && role != DeviceRole::AudioEffect) ||
            (kind == "midi_effect" && role != DeviceRole::MidiEffect) ||
            (role == DeviceRole::Instrument && instrument) ||
            deviceInsertPosition(order, role, order.size()) != order.size())
            throw std::runtime_error("Invalid device order in the preset.");
        if (role == DeviceRole::Instrument) instrument = true;
        const auto id = ids.next("devices");
        const auto index = static_cast<std::int64_t>(order.size());
        Payload insert{{"id", id}, {"chain", chain}, {"ord", index}, {"name", device.name},
                       {"enabled", device.enabled}, {"rack", !rackKind.empty()}};
        if (rackKind.empty()) insert["ref"] = reference;
        else insert["rackKind"] = std::string(rackKind);
        if (!device.route.empty()) insert["route"] = device.route;
        if (!device.presetName.empty()) insert["preset"] = device.presetName;
        append("device.insert", std::move(insert), "device", id);
        order.push_back({id, index, role, !rackKind.empty()});
        added.push_back(id);
    }
    return added;
}

namespace preset {
namespace {
// Share the id allocator and registration table across the entire pending
// track. A nested chain cannot see the other pending rows in SQLite yet.
struct RackInserter {
    SQLite::Database &db;
    RowIds ids;
    const ResolvePlugin &resolve;
    RackLoad &result;
    PresetReferences references;

    RackInserter(SQLite::Database &database, const ResolvePlugin &resolver, RackLoad &load, std::int64_t retained,
                 const MixFunctionAvailable &available, std::optional<std::int64_t> existingTrack)
        : db(database), ids(database), resolve(resolver), result(load), references{{}, {}, available, existingTrack} {
        ids.reserve("devices", retained);
    }
    rows::PluginRef reference(const Preset &value, bool midi) const {
        const auto &key = value.device;
        if (key.format == "internal") {
            rows::PluginRef ref;
            ref.format = key.format;
            ref.uid = key.uid;
            ref.shellId = key.shellId;
            return ref;
        }
        const auto installed = resolve ? resolve(key, midi) : std::nullopt;
        if (!installed || Identity{installed->format, installed->uid, installed->shellId} != key)
            throw std::runtime_error("A plug-in in the preset is unavailable: " + value.deviceName);
        return *installed;
    }
    void addInfo(const char *kind, std::int64_t id, const std::optional<std::string> &text) {
        if (!text || !db.tableExists("object_info")) return;
        auto &note = result.insert.requests.emplace_back();
        note.opType = "info.setText";
        note.targetKind = kind;
        note.targetId = id;
        note.payload = {{"kind", kind}, {"id", id}, {"text", *text}};
    }
    void settings(Preset &value, std::int64_t id, unsigned depth) {
        const auto *info = value.device.format == "internal" ? findBrowserDevice(value.device.uid) : nullptr;
        if (info && !info->rackKind.empty()) {
            // Ordinary children take their notes through appendDevicePreset.
            addInfo("device", id, value.infoText);
            append(value, id, 0, depth);
        } else {
            result.settings.emplace_back(id, std::move(value));
        }
    }
    void append(Preset &rack, std::int64_t parent, std::int64_t ordinal, unsigned depth) {
        const auto *info = findBrowserDevice(rack.device.uid);
        if (depth > 32 || !info || info->rackKind.empty() || rack.device.format != "internal" || rack.device.shellId)
            throw std::runtime_error("Invalid nested rack in chain preset.");
        const bool midi = info->rackKind != "audio_effect";
        if (rack.chainSelector) {
            auto& selector = result.insert.requests.emplace_back();
            selector.opType = "device.setParam";
            selector.payload = {{"dev", parent}, {"param", "chain_selector"}, {"norm", *rack.chainSelector}};
        }
        std::vector<std::int64_t> chainIds;
        for (auto &row : rack.chains) {
            const auto chain = ids.next("device_chains");
            OpRequest request;
            request.opType = "chain.create";
            request.targetKind = "chain";
            request.targetId = chain;
            request.payload = {{"id", chain}, {"device", parent}, {"ord", ordinal}, {"name", row.name},
                               {"muted", row.muted}, {"soloed", row.soloed}};
            if (ordinal < std::numeric_limits<std::int64_t>::max()) ++ordinal;
            chainIds.push_back(chain);
            if (row.drum) {
                Payload mapping{{"return", row.drum->isReturn}};
                if (row.drum->receive) mapping["receive"] = *row.drum->receive;
                if (row.drum->play) mapping["play"] = *row.drum->play;
                if (row.drum->choke) mapping["choke"] = *row.drum->choke;
                request.payload["drum"] = std::move(mapping);
            }
            if (row.color && db.tableExists("device_chain_colors")) request.payload["color"] = *row.color;
            if (row.keyZone) request.payload["keyZone"] = *row.keyZone;
            if (row.velZone) request.payload["velZone"] = *row.velZone;
            if (row.chainZone) request.payload["chainZone"] = *row.chainZone;
            result.insert.requests.push_back(std::move(request));
            if (row.volumeDb != 0.0) {
                auto& gain = result.insert.requests.emplace_back();
                gain.opType = "chain.setVolume";
                gain.payload = {{"id", chain}, {"db", row.volumeDb}};
            }
            if (row.pan != 0.0) {
                auto& pan = result.insert.requests.emplace_back();
                pan.opType = "chain.setPan";
                pan.payload = {{"id", chain}, {"pan", row.pan}};
            }
            addInfo("chain", chain, row.infoText);
            std::vector<detail::TrackDeviceSpec> specs;
            for (const auto &item : row.devices)
                specs.push_back({reference(item.preset, midi), item.name, item.enabled, item.route, item.presetName});
            const auto added = appendPresetDevices(db, ids, references, result.insert.requests, chain, specs, info->rackKind);
            for (std::size_t i = 0; i < added.size(); ++i) {
                auto &item = row.devices[i];
                item.preset.name = item.presetName;
                settings(item.preset, added[i], depth + 1);
            }
        }
        // A return can follow the pad in the preset. Connect only after
        // all sibling chains have their own new identities.
        for (std::size_t i = 0; i < rack.chains.size(); ++i) {
            const auto& row = rack.chains[i];
            for (const auto& [position, gainDb] : row.sends) {
                auto& send = result.insert.requests.emplace_back();
                send.opType = "chain.setDrumSend";
                send.payload = {{"id", ids.next("rack_chain_sends")}, {"chain", chainIds[i]}, {"db", gainDb}};
                if (row.drum && row.drum->isReturn) {
                    SQLite::Statement destination(db, "SELECT id FROM tracks WHERE kind='return' "
                        "ORDER BY index_in_parent,id LIMIT 1 OFFSET ?");
                    if (!std::in_range<std::int64_t>(position)) throw std::runtime_error("Invalid song return.");
                    destination.bind(1, static_cast<std::int64_t>(position));
                    if (!destination.executeStep()) throw std::runtime_error("The song has no matching Drum Rack return track.");
                    send.payload["returnTrack"] = destination.getColumn(0).getInt64();
                } else {
                    send.payload["returnChain"] = chainIds.at(position);
                }
            }
        }
    }
};
} // namespace

RackLoad prepareTrackDefault(Store &store, std::vector<OpRequest> requests, TrackDefault &devices,
                             std::int64_t retainedDeviceId, const ResolvePlugin &resolve,
                             const MixFunctionAvailable &mixAvailable) {
    if (requests.empty() || requests.front().opType != "track.create")
        throw std::runtime_error("A default chain needs a new track.");
    const auto track = integer(requests.front().payload.at("id"));
    const bool midi = requests.front().payload.at("kind") == "midi";
    RackLoad result;
    auto &prepared = result.insert;
    prepared.options.expectHead.emplace(OpJournal(store).headSeq());
    prepared.requests = std::move(requests);
    RackInserter writer(store.db(), resolve, result, retainedDeviceId, mixAvailable, std::nullopt);
    const auto chain = writer.ids.next("device_chains");
    auto &create = prepared.requests.emplace_back();
    create.opType = "chain.create";
    create.targetKind = "chain";
    create.targetId = chain;
    create.payload = {{"id", chain}, {"track", track}, {"ord", 0}, {"name", "Devices"}};
    std::vector<detail::TrackDeviceSpec> specs;
    for (const auto &item : devices)
        specs.push_back({writer.reference(item.preset, midi), item.preset.name, item.enabled});
    const auto added = appendPresetDevices(store.db(), writer.ids, writer.references, prepared.requests, chain,
                                           specs, midi ? "instrument" : "audio_effect");
    for (std::size_t i = 0; i < added.size(); ++i) writer.settings(devices[i].preset, added[i], 0);
    prepared.ok = true;
    return result;
}
} // namespace preset

preset::RackLoad preset::prepareChain(Store &store, Preset &preset, std::int64_t track,
                                      std::optional<std::int64_t> selected, std::int64_t retainedDeviceId,
                                      const ResolvePlugin &resolve, const MixFunctionAvailable &mixAvailable) {
    auto &db = store.db();
    if (store.readOnly()) throw std::runtime_error("The project is read-only.");
    const auto *root = findBrowserDevice(preset.device.uid);
    if (!root || root->rackKind.empty() || preset.device.format != "internal" || preset.device.shellId ||
        preset.chains.size() != 1)
        throw std::runtime_error("Choose a single rack chain preset.");
    (void)editableTrackKind(db, track, "loaded");
    RackLoad result;
    auto &prepared = result.insert;
    std::int64_t first = 0;
    if (selected) {
        SQLite::Statement existing(db, "SELECT chain_id FROM devices WHERE id=? AND is_rack=1 AND rack_kind=?");
        existing.bind(1, *selected);
        existing.bind(2, std::string(root->rackKind));
        if (existing.executeStep()) {
            prepared.chainId = existing.getColumn(0).getInt64();
            if (detail::deviceChainOwner(db, prepared.chainId) != track)
                throw std::runtime_error("The selected rack changed tracks.");
            detail::requireDeviceChainRole(db, prepared.chainId, detail::deviceRole(root->rackKind));
            prepared.sourceFile = identity(db);
            prepared.options.expectHead.emplace(OpJournal(store).headSeq());
            prepared.deviceId = *selected;
            SQLite::Statement tail(db, "SELECT max(ord) FROM device_chains WHERE parent_device_id=?");
            tail.bind(1, *selected);
            if (tail.executeStep() && !tail.getColumn(0).isNull()) {
                const auto last = tail.getColumn(0).getInt64();
                if (last == std::numeric_limits<std::int64_t>::max()) throw std::runtime_error("No room for a chain.");
                first = last + 1;
            }
            prepared.ok = true;
        }
    }
    if (!prepared.ok) {
        prepared = prepareBuiltinInsert(store, root->uid, track, selected, retainedDeviceId);
        if (!prepared.ok) throw std::runtime_error(prepared.error);
    }
    RackInserter writer(db, resolve, result, retainedDeviceId, mixAvailable, track);
    writer.ids.reserve("devices", prepared.deviceId);
    writer.ids.reserve("device_chains", prepared.chainId);
    writer.append(preset, prepared.deviceId, first, 0);
    return result;
}

static PreparedBuiltinInsert prepareBuiltin(Store& store,std::string_view uid,std::int64_t track,std::optional<std::int64_t> before,
    std::int64_t retainedDeviceId,std::span<const OpRequest> newTrack,bool exclusiveArm,std::optional<std::int64_t> replace = {},
    std::optional<std::int64_t> padChain = {}) {
    static constexpr BuiltinInfo layers{detail::kPadLayersUid,"Instrument Rack","Instruments","Instruments",0,true,true,true};
    const auto* info = uid==kDrumRackUid ? &kDrumRackInfo
        : padChain && uid==layers.uid ? &layers
        : replace ? findBuiltin(uid) : findBrowserDevice(uid);
    if(!info || !info->available) {
        PreparedBuiltinInsert result;
        result.error=info?std::string(info->name)+" is not available through this built-in loader":"unknown built-in device";
        return result;
    }
    const auto ref = builtinReference(*info);
    return prepareInsert(store,ref,track,before,retainedDeviceId,newTrack,exclusiveArm,nullptr,replace,padChain,info->rackKind);
}
PreparedBuiltinInsert detail::preparePadBuiltin(Store& store, std::string_view uid, std::int64_t track,
    std::int64_t chain, std::int64_t retainedDeviceId) {
    return prepareBuiltin(store, uid, track, {}, retainedDeviceId, {}, false, {}, chain);
}
static PreparedBuiltinInsert preparePlugin(Store& store,const rows::PluginRef& ref,std::int64_t track,
    std::optional<std::int64_t> before,const PluginInsertOptions& options,std::int64_t retainedDeviceId,
    std::span<const OpRequest> newTrack,std::optional<std::int64_t> replace = {},
    std::optional<std::int64_t> padChain = {}) {
    if((ref.format!="vst3" && ref.format!="clap") || ref.uid.empty() || ref.name.empty()) {
        PreparedBuiltinInsert result;result.error="Select a VST3 or CLAP plug-in with a valid identity";return result;
    }
    if (options.replaceInstrument && detail::deviceRole(ref.subtype) != detail::DeviceRole::Instrument) {
        PreparedBuiltinInsert result;result.error="only an instrument can replace the current instrument";return result;
    }
    if (options.expressionRoute && *options.expressionRoute != engine::RouteChoice::Auto &&
        *engine::routeChoiceName(*options.expressionRoute) == '\0') {
        PreparedBuiltinInsert result;result.error="unknown plug-in expression route";return result;
    }
    return prepareInsert(store,ref,track,before,retainedDeviceId,newTrack,options.exclusiveArm,&options,replace,padChain);
}
PreparedBuiltinInsert prepareDrumDevice(Store& store, DrumTarget target, const rows::PluginRef& ref,
                                        std::int64_t retainedDeviceId, PluginInsertOptions options) {
    try {
        auto& db = store.db();
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(db.getHandle())!=0) read.emplace(db,SQLite::TransactionBehavior::DEFERRED);
        if (!db.tableExists("rack_drum_chains")) throw std::runtime_error("Drum pads require song format 1.44.");
        (void)editableTrackKind(db,target.track,"loaded");
        SQLite::Statement owner(db,"SELECT chain_id FROM devices WHERE id=? AND is_rack=1 AND rack_kind='drum'");
        owner.bind(1,target.rack);
        if (!owner.executeStep() || chainOwner(db,owner.getColumn(0).getInt64())!=target.track)
            throw std::runtime_error("The selected Drum Rack changed.");
        const bool output = target.returnChain!=0;
        if (!output && (target.key<0 || target.key>127)) throw std::runtime_error("Choose a drum pad.");

        const auto* builtin = ref.format=="internal" ? findBuiltin(ref.uid) : nullptr;
        if (ref.format=="internal" && !builtin) throw std::runtime_error("Choose an instrument or effect.");
        const auto role = builtin ? (builtin->instrument ? detail::DeviceRole::Instrument :
                                     builtin->category=="MIDI Effects" ? detail::DeviceRole::MidiEffect :
                                     detail::DeviceRole::AudioEffect) : detail::deviceRole(ref.subtype);
        if (output && role!=detail::DeviceRole::AudioEffect)
            throw std::runtime_error("Only audio effects belong on a drum return.");
        SQLite::Statement pad(db, "SELECT c.id FROM device_chains c JOIN rack_drum_chains m ON m.chain_id=c.id "
                                  "WHERE c.parent_device_id=? AND m.is_return=? AND "
                                  "CASE WHEN m.is_return THEN c.id ELSE m.receive_note END=?");
        pad.bind(1,target.rack);
        pad.bind(2,output ? 1 : 0);
        pad.bind(3,output ? target.returnChain : static_cast<std::int64_t>(target.key));
        const bool exists = pad.executeStep();
        if (output && !exists) throw std::runtime_error("The drum return changed.");
        const auto chain = exists ? pad.getColumn(0).getInt64() : RowIds(db).next("device_chains");
        if (exists && pad.executeStep()) throw std::runtime_error("Choose a single chain for this device.");
        options.replaceInstrument = role==detail::DeviceRole::Instrument;
        options.exclusiveArm = false;
        auto result = builtin ? detail::preparePadBuiltin(store,ref.uid,target.track,chain,retainedDeviceId)
                              : preparePlugin(store,ref,target.track,{},options,retainedDeviceId,{},{},chain);
        if (!result.ok || exists) return result;
        SQLite::Statement last(db,"SELECT coalesce(max(ord),-1) FROM device_chains WHERE parent_device_id=?");
        last.bind(1,target.rack);
        if (!last.executeStep() || last.getColumn(0).getInt64()==std::numeric_limits<std::int64_t>::max())
            throw std::runtime_error("Drum chain order is exhausted.");
        OpRequest create;
        create.opType = "chain.create";
        create.label = result.requests.front().label;
        create.targetKind = "chain";
        create.targetId = chain;
        create.payload = {{"id",chain},{"device",target.rack},{"ord",last.getColumn(0).getInt64()+1},
                          {"name",builtin ? std::string(builtin->name) : ref.name},
                          {"drum",{{"receive",target.key},{"play",60}}}};
        result.requests.insert(result.requests.begin(),std::move(create));
        return result;
    } catch (const std::exception& e) {
        PreparedBuiltinInsert refused;
        refused.error = e.what();
        return refused;
    }
}
PreparedBuiltinInsert prepareBuiltinInsert(Store& store,std::string_view uid,std::int64_t track,std::optional<std::int64_t> before,
    std::int64_t retainedDeviceId,std::span<const OpRequest> newTrack,bool exclusiveArm) {
    return prepareBuiltin(store,uid,track,before,retainedDeviceId,newTrack,exclusiveArm);
}
PreparedBuiltinInsert preparePluginInsert(Store& store,const rows::PluginRef& ref,std::int64_t track,
    std::optional<std::int64_t> before,const PluginInsertOptions& options,std::int64_t retainedDeviceId,
    std::span<const OpRequest> newTrack) {
    return preparePlugin(store,ref,track,before,options,retainedDeviceId,newTrack);
}
PreparedBuiltinInsert prepareBuiltinReplacement(Store& store, std::string_view uid, std::int64_t targetDevice,
    std::int64_t retainedDeviceId) {
    return prepareBuiltin(store,uid,0,{},retainedDeviceId,{},false,targetDevice);
}
PreparedBuiltinInsert preparePluginReplacement(Store& store, const rows::PluginRef& ref, std::int64_t targetDevice,
    std::int64_t retainedDeviceId) {
    return preparePlugin(store,ref,0,{},{},retainedDeviceId,{},targetDevice);
}
PreparedDeviceMove prepareDeviceMove(Store& store, DeviceMoveSource source, std::int64_t track,
                                    std::optional<std::int64_t> before) {
    return prepareDeviceMove(store, std::span(&source, 1), track, before);
}
PreparedDeviceMove prepareDeviceMove(Store& store, std::span<const DeviceMoveSource> sources, std::int64_t track,
                                    std::optional<std::int64_t> before) {
    PreparedDeviceMove result;
    try {
        if (store.readOnly()) throw std::runtime_error("project is read-only");
        if (sources.empty()) throw std::runtime_error("Select at least one device to move.");
        const auto& source = sources.front();
        std::set<std::int64_t> selected;
        for (const auto& member : sources) {
            if (member.track != source.track || member.chain != source.chain || !selected.insert(member.device).second)
                throw std::runtime_error("Select distinct devices in one chain to move together.");
        }

        auto& db = store.db();
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(db.getHandle()) != 0)
            read.emplace(db, SQLite::TransactionBehavior::DEFERRED);
        result.source = appliedSource(store);
        result.options.expectHead.emplace(OpJournal(store).headSeq());
        const auto sourceKind = editableTrackKind(db, source.track);
        const auto targetKind = track == source.track ? sourceKind : editableTrackKind(db, track);
        detail::requireDeviceInsertTrack(db, track);
        auto from = detail::deviceChainOrder(db, source.chain);
        const auto isSelected = [&](const auto& device) { return selected.contains(device.id); };
        const auto first = std::find_if(from.begin(), from.end(), isSelected);
        const auto last = std::find_if_not(first, from.end(), isSelected);
        if (!std::cmp_equal(last - first, selected.size()) || chainOwner(db, source.chain) != source.track)
            throw std::runtime_error("The selected devices no longer form one contiguous range in their chain.");
        if (before && track == source.track && selected.contains(*before)) {
            result.ok = true;
            return result;
        }
        const std::vector<detail::ChainDevice> moved(first, last);
        if (source.track != track && targetKind != "midi" && targetKind != "instrument" &&
            std::ranges::any_of(moved, [](const auto& device) { return device.role != detail::DeviceRole::AudioEffect; }))
            throw std::runtime_error("MIDI effects and instruments need a MIDI track.");
        if (source.track != track) {
            std::set<mix::Function> functions;
            SQLite::Statement descendants(db,
                "WITH RECURSIVE tree(id,plugin_ref_id) AS ("
                " SELECT id,plugin_ref_id FROM devices WHERE id=?"
                " UNION SELECT d.id,d.plugin_ref_id FROM devices d"
                " JOIN device_chains c ON c.id=d.chain_id JOIN tree t ON t.id=c.parent_device_id)"
                " SELECT p.uid FROM tree t JOIN plugin_refs p ON p.id=t.plugin_ref_id WHERE p.format='internal'");
            for (const auto& member : moved) {
                descendants.bind(1, member.id);
                while (descendants.executeStep()) {
                    const auto* function = mix::functionForUid(descendants.getColumn(0).getString());
                    if (!function) continue;
                    if (!functions.insert(function->kind).second)
                        throw std::runtime_error("A channel can hold only one copy of each native mix function.");
                    requireFunctionAbsent(db, track, function->uid);
                }
                descendants.reset();
            }
        }

        std::optional<std::int64_t> destination;
        if (before) {
            SQLite::Statement anchor(db, "SELECT chain_id FROM devices WHERE id=?");
            anchor.bind(1, *before);
            if (!anchor.executeStep()) throw std::runtime_error("The destination device changed before the drop.");
            destination = anchor.getColumn(0).getInt64();
            if (chainOwner(db, *destination, &selected) != track)
                throw std::runtime_error("The destination device belongs to another track.");
        } else {
            SQLite::Statement root(db, "SELECT id FROM device_chains WHERE track_id=? ORDER BY ord DESC,id DESC LIMIT 1");
            root.bind(1, track);
            if (root.executeStep()) destination = root.getColumn(0).getInt64();
        }
        if (destination)
            for (const auto& member : moved)
                detail::requireDeviceChainRole(db, *destination, member.role);
        const auto originalPosition = static_cast<std::size_t>(first - from.begin());
        from.erase(first, last);
        const bool sameChain = destination == source.chain;
        auto to = sameChain ? std::move(from) : destination ? detail::deviceChainOrder(db, *destination)
                                                          : std::vector<detail::ChainDevice>{};
        const auto isInstrument = [](const auto& device) { return device.role == detail::DeviceRole::Instrument; };
        if (!sameChain && std::ranges::any_of(moved, isInstrument)) {
            if (std::ranges::any_of(to, isInstrument))
                throw std::runtime_error("The destination chain already has an instrument.");
            if (std::ranges::count_if(moved, isInstrument) > 1)
                throw std::runtime_error("Only one instrument can move to a different chain.");
        }
        const auto anchor = before ? std::find_if(to.begin(), to.end(), [&](const auto& device) { return device.id == *before; }) : to.end();
        if (before && anchor == to.end()) throw std::runtime_error("The destination device changed before the drop.");
        const auto requested = static_cast<std::size_t>(anchor - to.begin());
        if (!std::ranges::is_sorted(moved, {}, &detail::ChainDevice::role))
            throw std::runtime_error("The selected devices cannot move together in their current order.");
        // The last role sets the earliest position, and the first role sets
        // the latest. The whole selection must fit at one position.
        const auto earliest = detail::deviceInsertPosition(to, moved.back().role, 0);
        const auto latest = detail::deviceInsertPosition(to, moved.front().role, to.size());
        if (earliest > latest) throw std::runtime_error("There is no position for all selected devices in this chain.");
        const auto position = std::clamp(requested, earliest, latest);
        if (sameChain && position == originalPosition) {
            result.ok = true;
            return result;
        }

        const auto append = [&](const char* op, Payload payload, const char* kind, std::int64_t id) {
            OpRequest request;
            request.opType = op;
            request.payload = std::move(payload);
            request.label = moved.size() == 1 ? "Move Device" : "Move Devices";
            request.targetKind = kind;
            request.targetId = id;
            result.requests.push_back(std::move(request));
        };
        // An instrument arriving from another track takes the MIDI stream, so the
        // track's MIDI To goes in the same edit, as on insertion.
        if (source.track != track && std::ranges::any_of(moved, isInstrument)) {
            if (db.tableExists("midi_track_outputs")) {
                SQLite::Statement internal(db, "SELECT 1 FROM midi_track_outputs WHERE track_id=?");
                internal.bind(1, track);
                if (internal.executeStep())
                    append("routing.setMidiTrackOutput", {{"id", track}}, "track", track);
            }
            SQLite::Statement hardware(db, "SELECT id,channel_map FROM routing WHERE src_kind='track' AND src_id=? "
                                           "AND dst_kind='hw_out' AND dst_id=0 AND kind='main' "
                                           "AND channel_map IS NOT NULL ORDER BY id");
            hardware.bind(1, track);
            while (hardware.executeStep()) {
                const auto map = hardware.getColumn(1);
                if (rows::decodeMidiOutput({static_cast<const std::byte*>(map.getBlob()),
                                            static_cast<std::size_t>(map.getBytes())}))
                    append("routing.disconnect", {{"id", hardware.getColumn(0).getInt64()}}, "routing",
                           hardware.getColumn(0).getInt64());
            }
        }
        if (!destination) {
            destination = RowIds(db).next("device_chains");
            append("chain.create", {{"id", *destination}, {"track", track}, {"ord", 0}, {"name", "Devices"}},
                   "chain", *destination);
        }
        to.insert(to.begin() + static_cast<std::ptrdiff_t>(position), moved.begin(), moved.end());
        const auto renumber = [&](const std::vector<detail::ChainDevice>& order, std::int64_t chain) {
            if (!std::in_range<std::int64_t>(order.size())) throw std::runtime_error("device order is exhausted");
            for (std::size_t i = 0; i < order.size(); ++i) {
                const auto ordinal = static_cast<std::int64_t>(i);
                if (order[i].ord != ordinal || (chain != source.chain && isSelected(order[i])))
                    append("device.move", {{"id", order[i].id}, {"chain", chain}, {"ord", ordinal}},
                           "device", order[i].id);
            }
        };
        if (!sameChain) renumber(from, source.chain);
        renumber(to, *destination);
        result.ok = true;
    } catch (const std::exception& error) { result.error = error.what(); }
    return result;
}
CommitResult commitDeviceMove(Store& store, const PreparedDeviceMove& prepared, Actor actor) {
    CommitResult result;
    if (!prepared.ok) { result.error = prepared.error; return result; }
    if (!prepared.source.alive() || !prepared.source.sameConnection(appliedSource(store))) {
        result.error = "project changed after the device move was prepared";
        result.stale = true;
        return result;
    }
    auto requests = prepared.requests;
    for (auto& request : requests) request.actor = actor;
    return OpJournal(store).commitCaptured(requests, prepared.source, prepared.options, {});
}
CommitResult commitBuiltinInsert(Store& store,const PreparedBuiltinInsert& prepared,Actor actor) {
    CommitResult result;if(!prepared.ok){result.error=prepared.error;return result;}
    if(identity(store.db())!=prepared.sourceFile){result.error="project changed after built-in insertion preparation";result.stale=true;return result;}
    auto requests=prepared.requests;for(auto& request:requests)request.actor=actor;
    return OpJournal(store).commit(requests,prepared.options);
}
}
