// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/sample_slots.hpp"
#include "adi/json_reader.hpp"
#include "adi/drum_pad.hpp"
#include "adi/row_ids.hpp"
#include "adi/edit_time.hpp"
#include "adi/ui/meters.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/blake3.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/store.hpp"
#include "juce/builtin_samples.hpp"
#include "juce/pd_declarations.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <iterator>
#include <limits>
#include <set>
#include <stdexcept>
namespace adi {
namespace {
// SC-609 applies its playback modes to OneShot only; a drop preset may name another instrument.
constexpr std::string_view oneShotUid = "org.adidaw.builtin.oneshot";
constexpr std::int32_t sampleInstrumentSlot = 1;
constexpr std::string_view colorCabUid = "org.adidaw.builtin.color-cab";
constexpr std::string_view sampleStateHint = "adi.builtin.sample.cbor.v1";
struct SampleDeviceTarget {
    std::string uid;
    std::int64_t chainId = 0;
};
SampleDeviceTarget sampleDeviceTarget(Store& store,std::int64_t device) {
    SQLite::Statement selected(store.db(),"SELECT p.format,p.uid,d.chain_id FROM devices d JOIN plugin_refs p ON p.id=d.plugin_ref_id WHERE d.id=?");selected.bind(1,device);
    if(!selected.executeStep() || selected.getColumn(0).getString()!="internal")throw std::runtime_error("sample assignment needs a supported built-in device");
    return {selected.getColumn(1).getString(), selected.getColumn(2).getInt64()};
}
void checkSlot(std::string_view uid, std::int32_t slot) {
    const auto* info = findBuiltin(uid);
    if(!info||!info->available)throw std::runtime_error("sample device backend is unavailable");
    const auto declarations=device::parsePdDeclarations(builtinDeclarations(uid));
    if(std::none_of(declarations.samples.begin(),declarations.samples.end(),[&](const auto& value){return value.id==slot;}))
        throw std::runtime_error("device did not declare this sample slot");
    (void)device::inspectBuiltinSample(device::emptyBuiltinSample(uid,slot));
}
void requireEditableInstrumentTrack(SQLite::Database& db, std::int64_t track,
                                    const char* message = "A sample cannot replace an instrument on a frozen or locked track.") {
    SQLite::Statement row(db,
        "WITH RECURSIVE enclosing(id,parent_id,frozen,locked) AS ("
        " SELECT id,parent_id,frozen,locked FROM tracks WHERE id=?"
        " UNION SELECT t.id,t.parent_id,t.frozen,t.locked FROM tracks t JOIN enclosing e ON t.id=e.parent_id)"
        " SELECT 1 FROM enclosing WHERE frozen<>0 OR locked<>0 LIMIT 1");
    row.bind(1, track);
    if (row.executeStep()) throw std::runtime_error(message);
}
struct SavedSampleState {
    Payload value;
    std::string hint;
    dsp::ColorCabOptions options;
};
std::optional<SavedSampleState> colorCabState(const Store& store,std::int64_t deviceId) {
    SQLite::Statement row(store.db(),"SELECT state_hash,format_hint FROM plugin_state WHERE device_id=? AND stream_role='sample:1'");
    row.bind(1,deviceId);
    if(!row.executeStep())return std::nullopt;
    const auto bytes=store.getStateBlob(row.getColumn(0).getString());
    if(!bytes || bytes->empty() || bytes->size()>40u*1024u*1024u)throw std::runtime_error("Color Cab sample state is unavailable.");
    auto value=json_reader::fromCbor(*bytes);
    const auto info=device::inspectBuiltinSample(value);
    if(info.uid!=colorCabUid || info.slot!=1)throw std::runtime_error("Color Cab sample state does not match the device.");
    const auto hint=row.getColumn(1).getString();
    return SavedSampleState{std::move(value),hint.empty()?std::string(sampleStateHint):hint,info.colorCabOptions};
}
dsp::ColorCabOptions colorCabOptionsForReplacement(const Store& store,std::int64_t deviceId) {
    try {
        if (const auto saved = colorCabState(store, deviceId)) return saved->options;
    } catch (const std::runtime_error&) {
        // Clearing or replacing a damaged colour is also how a project recovers it.
    } catch (const Payload::exception&) {
    }
    return {};
}
void addState(PreparedSampleAssignment& prepared,const Payload& state,std::string_view hint=sampleStateHint) {
    auto bytes=Payload::to_cbor(state);const auto hash=media::blake3Bytes(std::as_bytes(std::span(bytes)));
    if(!hash)throw std::runtime_error("sample state hashing failed");
    prepared.blobs.push_back({hash.hex,std::move(bytes)});
    OpRequest request;request.opType="device.loadState";request.label="Assign device sample";request.targetKind="device";request.targetId=prepared.deviceId;
    request.payload={{"dev",prepared.deviceId},{"role","sample:"+std::to_string(state.at("slot").get<std::int32_t>())},
        {"hash",hash.hex},{"hint",hint}};
    prepared.requests.push_back(std::move(request));
}
// SC-609: a slot has no Arrangement position. Measure the first 24 bars of
// the project, including any changes of meter or tempo, and cap them at 64 s.
bool longOneShotSample(SQLite::Database& db, const Payload& state) {
    const auto frames = state.at("source_f32le").get_binary().size() / sizeof(float) /
                        state.at("channels").get<std::size_t>();
    const auto rate = state.at("sourceRate").get<double>();
    if (static_cast<double>(frames) > 64. * rate) return true;

    std::vector<textproj::Meter> meters;
    SQLite::Statement rows(db, "SELECT pos_ticks,numerator,denominator FROM time_signature_map "
                               "ORDER BY pos_ticks,id LIMIT 25");
    while (rows.executeStep()) {
        const auto at = rows.getColumn(0).getInt64();
        const auto n = rows.getColumn(1).getInt64(), d = rows.getColumn(2).getInt64();
        if (at < 0 || (!meters.empty() && at <= meters.back().start_ticks) ||
            n < 1 || n > 255 || d < 1 || d > 128 || (d & (d - 1)) != 0)
            continue;
        if (meters.empty() && at > 0) meters.emplace_back();
        meters.push_back({at, static_cast<std::uint16_t>(n), static_cast<std::uint16_t>(d)});
    }
    const auto end = ui::tickOf({25, 1, 1}, meters);
    if (!end) throw std::runtime_error("Cannot find the first 24 bars for the sample.");
    return static_cast<double>(frames) > edit::TimeMap(db).seconds(*end) * rate;
}
// ADR-0283 d14: short samples play once on a trigger, long ones loop in
// Classic. Both use the original sample clock. Change only the load controls.
void oneShotDefaults(SQLite::Database& db, PreparedSampleAssignment& prepared, bool staged, bool loop) {
    auto set = [&](const char* id, double initial, double value, double maximum) {
        SQLite::Statement current(db, "SELECT normalized_value FROM plugin_params WHERE device_id=? AND param_id=?");
        current.bind(1, prepared.deviceId);
        current.bind(2, id);
        const bool saved = !staged && current.executeStep();
        if ((saved ? current.getColumn(0).getDouble() : initial) == value) return;
        auto write = [&](double normalized) {
            OpRequest request;
            request.opType = "device.setParam";
            request.payload = {{"dev", prepared.deviceId}, {"param", id}, {"norm", normalized},
                               {"real", normalized * maximum}};
            request.targetKind = "device";
            request.targetId = prepared.deviceId;
            prepared.requests.push_back(std::move(request));
        };
        // On an existing instance, Undo must send the previous value to the
        // device before deleting a previously absent parameter row (ParamOps).
        if (!staged && !saved) write(initial);
        write(value);
    };
    set("1", 0., loop ? 0. : .5, 2.); // Mode: Classic or 1-Shot
    set("5", 1., loop ? 1. : 0., 1.); // Loop
    if (!loop) set("11", 0., 0., 1.); // Gate off: Trigger
}
PreparedSampleAssignment prepare(Store& store,std::int64_t deviceId,std::int32_t slot,const std::filesystem::path* file,
    double rate,std::int64_t utc,audio::DecodeCache* cache,std::string_view expectedHash={},std::string_view stagedUid={},
    RowIds* batchIds=nullptr, bool copyIn=true, std::set<std::string>* batchHashes=nullptr,
    std::stop_token stop={}) {
    PreparedSampleAssignment result;result.deviceId=deviceId;
    try {
        if(audio::onAudioThread)throw std::runtime_error("sample assignment belongs off the audio thread");
        if(stop.stop_requested())throw std::runtime_error("sample assignment cancelled");
        auto& db=store.db();std::optional<SQLite::Transaction> read;
        if(sqlite3_get_autocommit(db.getHandle())!=0)read.emplace(db,SQLite::TransactionBehavior::DEFERRED);
        std::string uid;
        if (stagedUid.empty()) {
            const auto target = sampleDeviceTarget(store, deviceId);
            requireEditableInstrumentTrack(db, detail::deviceChainOwner(db, target.chainId),
                                           "A sample cannot be edited on a frozen or locked track.");
            uid = target.uid;
        } else {
            uid = std::string(stagedUid);
        }
        checkSlot(uid,slot);result.sourceFile=media::pathUtf8(store.path());
        result.options.expectHead.emplace(OpJournal(store).headSeq());
        const auto options = uid == colorCabUid ? colorCabOptionsForReplacement(store, deviceId) : dsp::ColorCabOptions{};
        auto state = device::emptyBuiltinSample(uid, slot, options);
        if(file) {
            RowIds local(db);
            auto& ids = batchIds ? *batchIds : local;
            OpRequest import;const auto imported=media::prepareImport(store,*file,ids.next("media_files"),utc,import,cache,stop);
            if(!imported.ok)throw std::runtime_error(imported.error);
            result.mediaId=imported.mediaId;
            const auto hash=import.opType=="media.import" ? import.payload.at("row").at("hash_blake3").get<std::string>()
                                                          : media::mediaRow(db,result.mediaId).at("hash_blake3").get<std::string>();
            if(!expectedHash.empty() && hash!=expectedHash) {
                result.sourceChanged=true;
                throw std::runtime_error("The selected sample has changed since it was indexed.");
            }
            const auto source=file->is_absolute()?*file:media::projectFolder(store)/ *file;
            if(stop.stop_requested())throw std::runtime_error("sample assignment cancelled");
            const auto playable=cache?cache->playable(source,stop):source;
            try {state=device::captureBuiltinSample(uid,slot,source,playable,rate,options);}
            catch(...){if(cache)cache->release(playable);throw;}
            if(cache)cache->release(playable);
            if(stop.stop_requested())throw std::runtime_error("sample assignment cancelled");
            // The import and decode must describe the SAME content even if a
            // worker overwrote the file while preparation was reading it.
            if(state.at("mediaHash")!=hash) {
                result.sourceChanged=true;
                throw std::runtime_error("sample media changed during preparation");
            }
            if (!batchHashes || batchHashes->insert(hash).second) {
                if (copyIn)
                    result.imports.push_back(clip_edit::stageImportCopy(store, result.mediaId, import, source, hash, stop));
                if (!import.opType.empty()) result.requests.push_back(std::move(import));
            }
        }
        if (stagedUid.empty()) {
            SQLite::Statement existing(db,"SELECT 1 FROM plugin_state WHERE device_id=? AND stream_role=?");
            existing.bind(1,deviceId);existing.bind(2,"sample:"+std::to_string(slot));
            // The opener lets Undo empty an existing live slot before the
            // final inverse removes its row. Undo removes a staged device.
            if(!existing.executeStep())addState(result,device::emptyBuiltinSample(uid,slot));
        }
        addState(result,state);
        if (file && uid == oneShotUid && slot == sampleInstrumentSlot)
            oneShotDefaults(db, result, !stagedUid.empty(), longOneShotSample(db, state));
        for(auto& request:result.requests) {
            request.label=file?"Assign device sample":"Clear device sample";
            if(request.targetKind.empty()){request.targetKind="media";request.targetId=result.mediaId;}
        }
        result.ok=true;
    }catch(const std::exception& exception){result.error=exception.what();}
    return result;
}
}
PreparedSampleAssignment prepareSampleAssignment(Store& store,std::int64_t device,std::int32_t slot,
    const std::filesystem::path& path,double rate,std::int64_t utc,audio::DecodeCache* cache,std::string_view expectedHash,bool copyIn,
    std::stop_token stop) {
    return prepare(store,device,slot,&path,rate,utc,cache,expectedHash,{},nullptr,copyIn,nullptr,stop);
}
PreparedSampleAssignment prepareSampleClear(Store& store,std::int64_t device,std::int32_t slot){return prepare(store,device,slot,nullptr,48000,0,nullptr);}
PreparedSampleAssignment prepareColorCabDesign(Store& store,std::int64_t deviceId,dsp::ColorCabOptions options,double rate) {
    PreparedSampleAssignment result;result.deviceId=deviceId;
    try {
        if(audio::onAudioThread)throw std::runtime_error("sample assignment belongs off the audio thread");
        auto& db=store.db();std::optional<SQLite::Transaction> read;
        if(sqlite3_get_autocommit(db.getHandle())!=0)read.emplace(db,SQLite::TransactionBehavior::DEFERRED);
        const auto target=sampleDeviceTarget(store,deviceId);
        requireEditableInstrumentTrack(db, detail::deviceChainOwner(db, target.chainId),
                                       "A sample cannot be edited on a frozen or locked track.");
        const auto& uid=target.uid;
        if(uid!=colorCabUid)throw std::runtime_error("These design settings apply to Color Cab.");
        checkSlot(uid,1);
        result.sourceFile=media::pathUtf8(store.path());
        result.options.expectHead.emplace(OpJournal(store).headSeq());
        auto saved=colorCabState(store,deviceId);
        auto state=saved?std::move(saved->value):device::emptyBuiltinSample(uid,1);
        const auto previous = saved ? saved->options : dsp::ColorCabOptions{};
        if (options != previous) {
            if (!saved) addState(result,state);
            addState(result,device::rebuildColorCabSample(std::move(state),options,rate),
                     saved?std::string_view(saved->hint):sampleStateHint);
            auto sizeOnly = previous;
            sizeOnly.size = options.size;
            for (auto& request : result.requests)
                request.label = options == sizeOnly ? "Change Color Cab Size" : "Change Color Cab Design";
        }
        result.ok=true;
    } catch(const std::exception& e) {result.error=e.what();}
    return result;
}
PreparedSampleAssignment prepareDrumSamples(Store& store, std::int64_t track, std::int64_t rack,
    int firstKey, std::span<const std::filesystem::path> files, double rate, std::int64_t utc,
    audio::DecodeCache* cache, std::int64_t retainedDeviceId, bool layer, bool copyIn,
    std::stop_token stop, std::string_view sampleInstrumentUid) {
    try {
        if (audio::onAudioThread) throw std::runtime_error("Drum samples must be prepared off the audio thread.");
        if (stop.stop_requested()) throw std::runtime_error("Drum sample loading cancelled.");
        if (files.empty() || firstKey<0 || firstKey>127) throw std::runtime_error("Choose samples and a drum pad.");
        const bool stack = layer && files.size()>1;
        if (!stack && files.size()>static_cast<std::size_t>(128-firstKey))
            throw std::runtime_error("There are not enough pads above this note.");
        auto& db = store.db();
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(db.getHandle()) != 0)
            read.emplace(db, SQLite::TransactionBehavior::DEFERRED);
        if (!db.tableExists("rack_drum_chains")) throw std::runtime_error("Drum pads require song format 1.44.");
        requireEditableInstrumentTrack(db, track);
        SQLite::Statement owner(db, "SELECT chain_id FROM devices WHERE id=? AND is_rack=1 AND rack_kind='drum'");
        owner.bind(1, rack);
        if (!owner.executeStep() || detail::deviceChainOwner(db, owner.getColumn(0).getInt64()) != track)
            throw std::runtime_error("The selected Drum Rack changed.");
        RowIds ids(db);
        SQLite::Statement last(db, "SELECT coalesce(max(ord),-1) FROM device_chains WHERE parent_device_id=?");
        last.bind(1, rack);
        if (!last.executeStep()) throw std::runtime_error("The Drum Rack changed.");
        auto order = last.getColumn(0).getInt64();
        PreparedSampleAssignment batch;
        std::set<std::string> mediaHashes;
        bool newReference = false;
        const auto padChain = [&](int key, const std::string& name) {
            SQLite::Statement pad(db, "SELECT c.id FROM device_chains c JOIN rack_drum_chains m ON m.chain_id=c.id "
                                      "WHERE c.parent_device_id=? AND m.is_return=0 AND m.receive_note=? ORDER BY c.ord,c.id");
            pad.bind(1, rack);
            pad.bind(2, key);
            const bool occupied = pad.executeStep();
            const auto chain = occupied ? pad.getColumn(0).getInt64() : ids.next("device_chains");
            if (occupied && pad.executeStep()) throw std::runtime_error("Choose one layer to replace on this pad.");
            if (!occupied) {
                if (order==std::numeric_limits<std::int64_t>::max()) throw std::runtime_error("Drum chain order is exhausted.");
                OpRequest create;
                create.opType = "chain.create";
                create.targetKind = "chain";
                create.targetId = chain;
                create.payload = {{"id",chain},{"device",rack},{"ord",++order},
                                  {"name",name},{"drum",{{"receive",key},{"play",60}}}};
                batch.requests.push_back(std::move(create));
            }
            return chain;
        };
        std::int64_t nested = 0;
        if (stack) {
            const auto parent = padChain(firstKey, "Instrument Rack");
            auto layers = detail::preparePadBuiltin(store, detail::kPadLayersUid, track, parent, retainedDeviceId);
            if (!layers.ok) throw std::runtime_error(layers.error);
            nested = retainedDeviceId = layers.deviceId;
            for (auto& request : layers.requests) batch.requests.push_back(std::move(request));
        }
        for (std::size_t i=0; i<files.size(); ++i) {
            if (stop.stop_requested()) throw std::runtime_error("Drum sample loading cancelled.");
            const auto name = media::pathUtf8(files[i].stem());
            const auto chain = stack ? ids.next("device_chains") : padChain(firstKey + static_cast<int>(i),name);
            if (stack) {
                auto& create = batch.requests.emplace_back();
                create.opType = "chain.create";
                create.targetKind = "chain";
                create.targetId = chain;
                create.payload = {{"id",chain},{"device",nested},{"ord",static_cast<std::int64_t>(i)},{"name",name}};
            }
            auto insertion = detail::preparePadBuiltin(store, sampleInstrumentUid, track, chain, retainedDeviceId);
            if (!insertion.ok) throw std::runtime_error(insertion.error);
            retainedDeviceId = insertion.deviceId;
            auto sample = prepare(store, insertion.deviceId, sampleInstrumentSlot, &files[i], rate, utc, cache, {}, sampleInstrumentUid, &ids,
                                  copyIn, &mediaHashes, stop);
            if (!sample.ok) return sample;
            if (i==0) {
                batch.sourceFile = sample.sourceFile;
                batch.options = sample.options;
                batch.deviceId = insertion.deviceId;
                batch.mediaId = sample.mediaId;
            }
            // Every pad uses the same instrument default and shares its
            // reference. Import each media hash once across all pads.
            for (auto& request : insertion.requests) {
                if (request.opType=="pluginRef.register") {
                    if (newReference) continue;
                    newReference = true;
                }
                batch.requests.push_back(std::move(request));
            }
            for (auto& request : sample.requests) batch.requests.push_back(std::move(request));
            for (auto& file : sample.imports) batch.imports.push_back(std::move(file));
            batch.blobs.insert(batch.blobs.end(),std::make_move_iterator(sample.blobs.begin()),std::make_move_iterator(sample.blobs.end()));
        }
        for (auto& request : batch.requests)
            request.label = stack ? "Layer Drum Samples" : files.size()==1 ? "Load Drum Sample" : "Load Drum Samples";
        batch.ok = true;
        return batch;
    } catch (const std::exception& e) {
        PreparedSampleAssignment refused;
        refused.error = e.what();
        return refused;
    }
}

PreparedSampleAssignment prepareSampleInstrument(Store& store, std::int64_t track,
    const std::filesystem::path& file, double rate, std::int64_t utc,
    audio::DecodeCache* cache, std::int64_t retainedDeviceId, std::string_view sampleInstrumentUid, bool copyIn,
    std::stop_token stop) {
    try {
        if (audio::onAudioThread) throw std::runtime_error("sample assignment belongs off the audio thread");
        if (stop.stop_requested()) throw std::runtime_error("sample assignment cancelled");
        auto& db = store.db();
        std::optional<SQLite::Transaction> read;
        if (sqlite3_get_autocommit(db.getHandle()) != 0)
            read.emplace(db, SQLite::TransactionBehavior::DEFERRED);
        requireEditableInstrumentTrack(db, track);
        auto insertion = prepareBuiltinInsert(store, sampleInstrumentUid, track, {}, retainedDeviceId);
        if (!insertion.ok) throw std::runtime_error(insertion.error);
        auto prepared = prepare(store, insertion.deviceId, sampleInstrumentSlot, &file, rate, utc, cache, {}, sampleInstrumentUid,
                                nullptr, copyIn, nullptr, stop);
        if (!prepared.ok) return prepared;
        prepared.requests.insert(prepared.requests.begin(), std::make_move_iterator(insertion.requests.begin()),
                                  std::make_move_iterator(insertion.requests.end()));
        for (auto& request : prepared.requests) request.label = "Load Sample Instrument";
        return prepared;
    } catch (const std::exception& error) {
        PreparedSampleAssignment refused;
        refused.error = error.what();
        return refused;
    }
}
CommitResult commitSampleAssignment(Store& store,const PreparedSampleAssignment& prepared,Actor actor) {
    CommitResult result;
    if(audio::onAudioThread){result.error="sample assignment belongs off the audio thread";return result;}
    if(!prepared.ok){result.error=prepared.error;return result;}
    if(media::pathUtf8(store.path())!=prepared.sourceFile){result.error="project changed after sample preparation";result.stale=true;return result;}
    if(prepared.options.expectHead && OpJournal(store).headSeq()!=*prepared.options.expectHead){result.error="stale: the undo head moved";result.stale=true;return result;}
    try {
        // Immutable content follows the established ParamOps::writeBlobs
        // convention. A failed journal may retain unreferenced content only.
        SQLite::Transaction content(store.db());
        for(const auto& blob:prepared.blobs) {
            const auto hash=media::blake3Bytes(std::as_bytes(std::span(blob.bytes)));
            if(!hash||hash.hex!=blob.hash)throw std::runtime_error("sample state blob hash differs");
            SQLite::Statement insert(store.db(),"INSERT OR IGNORE INTO state_blobs(hash_blake3,data,size_bytes) VALUES(?,?,?)");
            insert.bind(1,blob.hash);insert.bind(2,blob.bytes.data(),static_cast<int>(blob.bytes.size()));insert.bind(3,static_cast<std::int64_t>(blob.bytes.size()));insert.exec();
            const auto stored=store.getStateBlob(blob.hash);
            if(!stored || *stored!=std::vector<std::byte>(reinterpret_cast<const std::byte*>(blob.bytes.data()),reinterpret_cast<const std::byte*>(blob.bytes.data()+blob.bytes.size())))
                throw std::runtime_error("stored sample state content differs from its hash");
        }
        content.commit();
        auto requests=prepared.requests;for(auto& request:requests)request.actor=actor;
        return clip_edit::commitWithImports(store, prepared.imports, prepared.options, [&](const CommitOptions& options) {
            return OpJournal(store).commit(requests, options);
        });
    }catch(const std::exception& exception){result.error=exception.what();return result;}
}
}
