// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/audio/io_audit.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/mix_function_edit.hpp"
#include "adi/mix_preset_file.hpp"
#include "adi/mix_presets.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <cstdio>
#include <limits>
#include <stdexcept>
namespace {
using namespace adi;
using namespace adi::mix;
int checks = 0, failures = 0;
void check(bool yes, const char *why) {
    ++checks;
    if (!yes) {
        ++failures;
        std::printf("FAIL %s\n", why);
    }
}
struct Fixture {
    test::TempDirectory temporary{"mix_presets", "atomic"};
    std::unique_ptr<Store> store;
    Fixture() {
        StoreError error{};
        store = Store::create(temporary.path() / "song.adi", error);
        if (!store)
            throw std::runtime_error(toString(error));
        store->db().exec(
            "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','A'),(2,'audio','Empty')");
        store->db().exec("INSERT INTO device_chains(id,track_id,name) VALUES(10,1,'Devices')");
        store->db().exec("INSERT INTO plugin_refs(id,format,uid,vendor,name,version,subtype) "
                         "VALUES(1,'clap','org.adidaw.mix.eq','Other','Ordinary','1','effect')");
        store->db().exec(
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(10,10,0,1,'Ordinary')");
    }
    std::int64_t add(Function kind) {
        auto p = prepareFunctionInsert(*store, kind, 1, true);
        check(p.ok && commitFunctionEdit(*store, p).ok, "fixture adds through prepared insertion");
        return p.deviceId;
    }
    std::string order() {
        return store->db()
            .execAndGet("SELECT group_concat(id,',') FROM (SELECT id FROM devices WHERE "
                        "chain_id=10 ORDER BY ord,id)")
            .getString();
    }
    int count(const char *table) {
        return store->db().execAndGet(std::string("SELECT count(*) FROM ") + table).getInt();
    }
    std::int64_t kindCount(Function kind) {
        SQLite::Statement q(store->db(),
                            "SELECT count(*) FROM devices d JOIN plugin_refs p ON "
                            "p.id=d.plugin_ref_id WHERE p.format='internal' AND p.uid=?");
        q.bind(1, std::string(functionInfo(kind)->uid));
        q.executeStep();
        return q.getColumn(0).getInt64();
    }
};
FunctionPreset image(Function kind, double value) {
    return {kind, {{"0", value}}, {{"state", Payload::to_cbor(Payload{{"authored", value}})}}};
}
void replacement() {
    Fixture f;
    const auto eq = f.add(Function::Eq), limiter = f.add(Function::Limiter);
    f.store->db().exec("INSERT INTO plugin_params(device_id,param_id,normalized_value) VALUES(" +
                       std::to_string(eq) + ",'0',.3)");
    auto old = prepareFunctionPreset(*f.store, eq, image(Function::Eq, .3));
    check(old.ok && commitPresetLoad(*f.store, old).ok,
          "fixture state and normalized overlay commit together");
    const auto order = f.order();
    const auto ordinary = detail::captureRow(f.store->db(), "devices", "id", 10);
    const auto ops = f.count("ops");
    const auto p = prepareMixSetPreset(
        *f.store, 1, {{image(Function::Eq, .8), image(Function::Compressor, .4)}});
    check(p.ok && f.count("ops") == ops && f.order() == order,
          "whole-set preparation does not mutate rows or history");
    const auto result = commitPresetLoad(*f.store, p);
    if (!result.ok)
        std::printf("preset refusal: %s\n", result.error.c_str());
    check(result.ok && f.kindCount(Function::Eq) == 1 && f.kindCount(Function::Limiter) == 0 &&
              f.kindCount(Function::Compressor) == 1,
          "replacement removes omitted functions and installs the complete requested set");
    check(detail::captureRow(f.store->db(), "devices", "id", 10) == ordinary,
          "ordinary plug-in identity, state and position are untouched");
    check(f.store->db()
                  .execAndGet("SELECT normalized_value FROM plugin_params WHERE device_id=" +
                              std::to_string(eq) + " AND param_id='0'")
                  .getDouble() == .8,
          "matching function retains identity and receives preset settings");
    check(History(*f.store).undo().ok && f.order() == order &&
              f.kindCount(Function::Limiter) == 1 && f.kindCount(Function::Compressor) == 0,
          "ONE Undo restores the former whole native set and exact order");
    check(f.store->db()
                  .execAndGet("SELECT normalized_value FROM plugin_params WHERE device_id=" +
                              std::to_string(eq) + " AND param_id='0'")
                  .getDouble() == .3,
          "the same Undo restores prior settings");
    check(History(*f.store).redo().ok && f.kindCount(Function::Limiter) == 0 &&
              f.kindCount(Function::Compressor) == 1,
          "ONE Redo reapplies the complete replacement");
    check(!detail::captureRow(f.store->db(), "devices", "id", limiter),
          "omitted function is absent from authored storage");
    check(!commitPresetLoad(*f.store, p).ok, "a sealed durable preset cannot mutate twice");
    const auto empty = prepareMixSetPreset(*f.store, 1, {});
    check(empty.ok && commitPresetLoad(*f.store, empty).ok && f.count("devices") == 1,
          "empty set removes all natives and keeps ordinary devices");
    check(History(*f.store).undo().ok && f.kindCount(Function::Eq) == 1 &&
              f.kindCount(Function::Compressor) == 1,
          "one Undo recovers an empty-set removal");
}
void placementAndRetainedIds() {
    Fixture fixture;
    const auto eq = fixture.add(Function::Eq);
    const auto limiter = fixture.add(Function::Limiter);
    // A manually placed EQ before an ordinary effect stays there. Limiter is
    // already in the native suffix. File order deliberately differs from chain order.
    fixture.store->db().exec("UPDATE devices SET ord = 2 WHERE id=10");
    fixture.store->db().exec("UPDATE devices SET ord = 3 WHERE id=" + std::to_string(limiter));
    fixture.store->db().exec("UPDATE devices SET ord = 0 WHERE id=" + std::to_string(eq));
    const auto originalOrder = fixture.order();
    const MixSetPreset set{{image(Function::Limiter, .1), image(Function::Deesser, .2),
                            image(Function::Eq, .3), image(Function::Compressor, .4),
                            image(Function::Gate, .5)}};
    const auto prepared = prepareMixSetPreset(*fixture.store, 1, set, {}, 1000);
    check(prepared.ok && commitPresetLoad(*fixture.store, prepared).ok,
          "mixed set with manually placed survivors loads");
    check(fixture.order() == std::to_string(eq) + ",10,1001,1002,1003," + std::to_string(limiter),
          "new functions avoid retained IDs, respect the ordinary boundary and precede Limiter");
    const auto kinds = fixture.store->db().execAndGet(
        "SELECT group_concat(name,',') FROM (SELECT name FROM devices ORDER BY ord,id)").getString();
    check(kinds == "EQ,Ordinary,Gate,Compressor,De-esser,Limiter",
          "new functions follow default order independent of file order");
    check(History(*fixture.store).undo().ok && fixture.order() == originalOrder,
          "one Undo restores identities and manual placement across the ordinary boundary");
    const auto fresh = prepareMixSetPreset(*fixture.store, 2, set);
    check(fresh.ok && commitPresetLoad(*fixture.store, fresh).ok, "load all native kinds on an empty channel");
    const auto freshKinds = fixture.store->db().execAndGet(
        "SELECT group_concat(name,',') FROM (SELECT d.name FROM devices d JOIN device_chains c "
        "ON d.chain_id=c.id WHERE c.track_id=2 ORDER BY d.ord,d.id)").getString();
    check(freshKinds == "Gate,EQ,Compressor,De-esser,Limiter", "full new set follows the default order");
}
void earlyVersionOne() {
    Fixture fixture;
    const auto eq = fixture.add(Function::Eq);
    fixture.store->db().exec("UPDATE devices SET enabled=0 WHERE id=" + std::to_string(eq));
    constexpr auto early = R"({"format":"adi.native-presets","version":1,"scope":"mixset","functions":[)"
                           R"({"uid":"org.adidaw.mix.eq","parameters":{"0":0.25},"states":{}},)"
                           R"({"uid":"org.adidaw.mix.limiter","parameters":{"0":0.5},"states":{}}]})";
    std::string error;
    const auto file = decodePreset(early, error);
    check(file && !file->set.functions.front().enabled.has_value(), "early v1 omits the native activator");
    if (!file)
        return;
    const auto prepared = prepareMixSetPreset(*fixture.store, 1, file->set);
    check(prepared.ok && commitPresetLoad(*fixture.store, prepared).ok, "early v1 set loads atomically");
    check(fixture.store->db().execAndGet("SELECT enabled FROM devices WHERE id=" + std::to_string(eq)).getInt() == 0 &&
              fixture.store->db().execAndGet("SELECT enabled FROM devices WHERE name='Limiter'").getInt() == 1,
          "absent activator preserves an existing bypass and enables a newly inserted function");
    check(History(*fixture.store).undo().ok && fixture.kindCount(Function::Limiter) == 0,
          "early v1 set uses the same single Undo");
    auto invalid = Payload::parse(early);
    invalid["functions"][0]["enabled"] = nullptr;
    check(!decodePreset(invalid.dump(), error), "a present but invalid activator is refused");
}
void singleAndRefusal() {
    Fixture f;
    const auto eq = f.add(Function::Eq), limiter = f.add(Function::Limiter);
    f.store->db().exec("INSERT INTO plugin_params(device_id,param_id,normalized_value) VALUES(" +
                       std::to_string(eq) + ",'0',.1)");
    const auto other = detail::captureRow(f.store->db(), "devices", "id", limiter);
    const auto order = f.order();
    auto p = prepareFunctionPreset(*f.store, eq, image(Function::Eq, .6));
    check(p.ok && commitPresetLoad(*f.store, p).ok && f.order() == order &&
              detail::captureRow(f.store->db(), "devices", "id", limiter) == other,
          "single-function load leaves all other functions and positions alone");
    check(!prepareFunctionPreset(*f.store, 10, image(Function::Eq, .1)).ok &&
              !prepareFunctionPreset(*f.store, eq, image(Function::Limiter, .1)).ok,
          "ordinary UID coincidence and wrong native kind refuse");
    check(!prepareFunctionPreset(*f.store, eq,
                                 image(Function::Eq, std::numeric_limits<double>::quiet_NaN()))
               .ok,
          "nonfinite normalized values refuse");
    auto stale = prepareFunctionPreset(*f.store, eq, image(Function::Eq, .9));
    const auto blobs = f.count("state_blobs"), ops = f.count("ops");
    f.store->db().exec("UPDATE plugin_params SET normalized_value=.2 WHERE device_id=" +
                       std::to_string(eq));
    check(!commitPresetLoad(*f.store, stale).ok && f.count("state_blobs") == blobs &&
              f.count("ops") == ops,
          "stale parameter set refuses without installing blobs or history");
    check(!prepareMixSetPreset(*f.store, 1, {{image(Function::Eq, .2), image(Function::Eq, .4)}})
                  .ok &&
              f.order() == order,
          "duplicate kinds refuse without partial replacement");
    audio::onAudioThread = true;
    const auto forbidden = prepareMixSetPreset(*f.store, 1, {});
    audio::onAudioThread = false;
    check(!forbidden.ok, "preset preparation refuses on the audio callback");
    const auto fresh =
        prepareMixSetPreset(*f.store, 2, {{image(Function::Eq, .2), image(Function::Limiter, .3)}});
    check(fresh.ok && commitPresetLoad(*f.store, fresh).ok &&
              f.store->db()
                      .execAndGet("SELECT count(*) FROM device_chains WHERE track_id=2")
                      .getInt() == 1,
          "multiple missing functions stage a single chain and unique identities");
}
void files() {
    Fixture f;
    std::string error;
    const PresetDocument single{PresetScope::Function, {{image(Function::Eq, .2)}}};
    const PresetDocument set{PresetScope::MixSet,
                             {{image(Function::Eq, .2), image(Function::Limiter, .8)}}};
    const auto encoded = encodePreset(single, error), encodedSet = encodePreset(set, error);
    check(encoded && decodePreset(*encoded, error) == single,
          "function carrier round-trips exact values and bytes");
    check(encodedSet && decodePreset(*encodedSet, error) == set,
          "different function objects may share numeric parameter keys");
    const auto empty = encodePreset({PresetScope::MixSet, {}}, error);
    check(empty && decodePreset(*empty, error) &&
              decodePreset(*empty, error)->set.functions.empty(),
          "empty Mix Set is a valid file");
    check(!encodePreset({PresetScope::Function, {}}, error), "empty single-function file refuses");
    if (!encoded)
        return;
    auto duplicate = *encoded;
    const auto at = duplicate.find("\"version\"");
    if (at != std::string::npos)
        duplicate.insert(at, "\"version\":1,");
    check(!decodePreset(duplicate, error),
          "duplicate JSON keys refuse instead of silently overwriting values");
    auto data = Payload::parse(*encoded);
    data["version"] = 2;
    check(!decodePreset(data.dump(), error), "future version refuses");
    data = Payload::parse(*encoded);
    data["functions"][0]["uid"] = "foreign.effect";
    check(!decodePreset(data.dump(), error), "foreign plug-in state cannot become a native preset");
    data = Payload::parse(*encoded);
    data["functions"][0]["states"]["state"] = "bad";
    check(!decodePreset(data.dump(), error), "malformed state encoding refuses");
    data = Payload::parse(*encoded);
    data["functions"][0]["parameters"]["0"] = true;
    check(!decodePreset(data.dump(), error), "boolean cannot silently become normalized gain");
    check(!decodePreset(std::string(20, '[') + "0" + std::string(20, ']'), error),
          "excessive nesting refuses");
    const auto file = f.temporary.path() /
                      std::filesystem::path(u8"preset-\u05d1\u05d3\u05d9\u05e7\u05d4.adifunction");
    check(writePreset(file, single).ok && readPreset(file, error) == single,
          "complete file round-trips at a Unicode path");
    const PresetDocument newer{PresetScope::Function, {{image(Function::Eq, .9)}}};
    check(!writePreset(file, newer).ok && readPreset(file, error) == single,
          "unconfirmed overwrite retains the old file");
    std::error_code ec;
    auto held = media::ProjectFileLease::openShared(file, ec);
    check(held && !writePreset(file, newer, true).ok && readPreset(file, error) == single,
          "held replacement target refuses without losing the old content");
    held.reset();
    check(writePreset(file, newer, true).ok && readPreset(file, error) == newer,
          "confirmed atomic replacement publishes the complete new file");
    auto invalid = newer;
    invalid.set.functions[0].parameters["0"] = 2;
    check(!writePreset(file, invalid, true).ok && readPreset(file, error) == newer,
          "invalid replacement leaves the previous file intact");
    bool clean = true;
    for (const auto &entry : std::filesystem::directory_iterator(f.temporary.path()))
        clean = clean && !media::pathUtf8(entry.path().filename()).starts_with(".adi-preset-");
    check(clean, "publication cleans only its private staging resources");
}
} // namespace
int main() {
    replacement();
    placementAndRetainedIds();
    earlyVersionOne();
    singleAndRefusal();
    files();
    std::printf("mix presets: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
