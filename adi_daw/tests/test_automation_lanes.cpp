// SPDX-License-Identifier: AGPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/auto_filter_scale.hpp"
#include "adi/automation_lanes.hpp"
#include "adi/blob.hpp"
#include "adi/digest.hpp"
#include "adi/edit_rows.hpp"
#include "adi/history.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>
namespace {
using namespace adi;
int checks=0,failures=0;
void check(bool ok,const char* label) { ++checks; if(!ok) { ++failures; std::printf("FAIL: %s\n",label); } }
std::unique_ptr<Store> project(const std::filesystem::path& path) {
    StoreError error=StoreError::Ok; auto s=Store::createEmpty(path,error);
    if(!s) throw std::runtime_error("create store");
    s->db().exec("INSERT INTO project(id,name) VALUES(1,'Lanes'); INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Track');"
        "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(1,1,'audio',0,0,960)");
    return s;
}
void stream(Store& s,std::int64_t id,bool clip,const std::vector<std::byte>& bytes) {
    SQLite::Statement q(s.db(),"INSERT INTO automation_data(id,lane_id,clip_id,data) VALUES(?,2,?,?)");
    q.bind(1,id); if(clip)q.bind(2,1);else q.bind(2);
    q.bind(3,bytes.data(),static_cast<int>(bytes.size())); q.exec();
}
std::vector<std::byte> bytesAt(Store& s,std::int64_t id) {
    SQLite::Statement q(s.db(),"SELECT data FROM automation_data WHERE id=?"); q.bind(1,id);
    if(!q.executeStep())return {};
    const auto col=q.getColumn(0); const auto* b=static_cast<const std::byte*>(col.getBlob()); return {b,b+col.getBytes()};
}
void run() {
    test::TempDirectory temp("automation","lanes"); auto s=project(temp.path()/"a.adi"), replay=project(temp.path()/"b.adi");
    OpJournal journal(*s),other(*replay); History history(*s);
    automation::LaneSpec spec; spec.id=2;spec.ownerId=1;spec.paramRef="volume";spec.paramName="Gain";
    spec.valueDomain="real";spec.unit="dB";spec.defaultValue=-6;spec.minValue=-60;spec.maxValue=12;spec.height=160;spec.visible=true;
    const auto empty=digestProject(*s).text; const auto create=automation::createLane(spec);
    check(journal.commit(create).ok,"create complete native lane");
    check(other.commit(create).ok && digestProject(*s).text==digestProject(*replay).text,"explicit row replay");
    const auto created=digestProject(*s).text;
    check(history.undo().ok && digestProject(*s).text==empty,"creation exact undo to absence");
    check(history.redo().ok && digestProject(*s).text==created,"creation redo");
    check(!journal.commit(create).ok && digestProject(*s).text==created,"duplicate lane ID refused atomically");
    auto bad=spec; bad.id=3;bad.ownerId=999;
    check(!journal.commit(automation::createLane(bad)).ok,"missing polymorphic owner refused");
    bad.ownerId=1;bad.ownerKind="mystery";
    check(!journal.commit(automation::createLane(bad)).ok,"unknown owner refused");
    bad=spec;bad.id=3;bad.timeBase=3;
    check(!journal.commit(automation::createLane(bad)).ok,"unknown time base refused");
    bad=spec;bad.id=3;bad.minValue=10;
    check(!journal.commit(automation::createLane(bad)).ok,"inconsistent default and bounds refused");
    bad=spec;bad.id=3;bad.defaultValue=std::numeric_limits<double>::quiet_NaN();
    check(!journal.commit(automation::createLane(bad)).ok,"nonfinite creation refused");
    bad=spec;bad.id=3;bad.paramRef="";
    check(!journal.commit(automation::createLane(bad)).ok,"empty parameter refused");
    auto wrong=create;wrong.payload["id"]=3;
    check(!journal.commit(wrong).ok,"payload and row ID mismatch refused");
    check(journal.commit(automation::setLaneEnabled(2,false)).ok,"disable native lane");
    check(s->db().execAndGet("SELECT enabled FROM automation_lanes WHERE id=2").getInt()==0,"enabled stored");
    check(history.undo().ok && digestProject(*s).text==created,"enable exact undo");
    check(journal.commit(automation::setLaneVisible(2,false)).ok,"hide lane");
    check(s->db().execAndGet("SELECT visible FROM automation_lanes WHERE id=2").getInt()==0,"visible stored");
    check(history.undo().ok && digestProject(*s).text==created,"visibility exact undo");
    const double precise=-6.1234567890123;
    check(journal.commit(automation::setDefaultValue(2,precise)).ok,"set double default");
    check(s->db().execAndGet("SELECT default_value FROM automation_lanes WHERE id=2").getDouble()==precise,"default precision retained");
    check(history.undo().ok && digestProject(*s).text==created,"default exact undo");
    check(!journal.commit(automation::setDefaultValue(2,13)).ok,"out-of-range default refused");
    check(!journal.commit(automation::setDefaultValue(999,0)).ok,"missing lane setter refused");
    check(!journal.commit(automation::deleteLane(999)).ok,"missing lane delete refused");
    check(!journal.commit(automation::clearLane(999)).ok,"missing lane clear refused");

    AutomationPoint point{};point.point_id=UINT64_MAX;point.time=12;point.value=-3;
    auto normal=writeStream<AutomationPoint>(FourCC::Automation,std::span<const AutomationPoint>(&point,1));
    StreamHeader h{};std::memcpy(&h,normal.data(),sizeof h);h.version=8;h.rec_size=40;h.flags|=0x100;
    auto future=normal;std::memcpy(future.data(),&h,sizeof h);future.insert(future.end(),8,std::byte{0xa5});future.push_back(std::byte{0xee});
    stream(*s,4,false,future);stream(*s,5,true,normal);
    const auto withData=digestProject(*s).text;
    check(journal.commit(automation::clearLane(2)).ok,"clear arrangement and clip streams together");
    const auto cleared=bytesAt(*s,4);StreamReader<AutomationPoint> reader(cleared,FourCC::Automation);
    check(reader.ok() && reader.count()==0 && reader.header().version==8 && reader.header().rec_size==40 &&
        reader.header().flags==h.flags && cleared.back()==std::byte{0xee},"clear retains future header and trailing bytes");
    const auto clearedClip=bytesAt(*s,5);StreamReader<AutomationPoint> clipReader(clearedClip,FourCC::Automation);
    check(clipReader.ok() && clipReader.count()==0,"clear retains empty clip slot");
    check(history.undo().ok && bytesAt(*s,4)==future && bytesAt(*s,5)==normal && digestProject(*s).text==withData,"clear exact full-stream undo");
    check(history.redo().ok && history.undo().ok,"clear redo and undo");
    check(journal.commit(automation::deleteLane(2)).ok,"delete populated lane");
    check(s->db().execAndGet("SELECT count(*) FROM automation_data").getInt()==0,"delete cascades streams");
    check(history.undo().ok && digestProject(*s).text==withData && bytesAt(*s,4)==future,"delete restores all metadata and opaque data");
    check(history.redo().ok && history.undo().ok,"populated lane delete redo");
    CommitOptions options; options.beforeCommit=[](SQLite::Database&,std::int64_t,std::string& err){err="reject";return false;};
    const auto del=automation::deleteLane(2);
    check(!journal.commit(std::span<const OpRequest>(&del,1),options).ok && digestProject(*s).text==withData,"caller rejection rolls back cascade and journal");
    s->db().exec("UPDATE automation_data SET data=x'00' WHERE id=5");
    check(!journal.commit(automation::clearLane(2)).ok && bytesAt(*s,4)==future,"malformed later stream rolls back earlier clear");
    // Undo must preserve legacy metadata without applying creation validation.
    s->db().exec("UPDATE automation_lanes SET value_domain='future',height=-3 WHERE id=2");
    const auto legacy=digestProject(*s).text;
    check(journal.commit(automation::deleteLane(2)).ok && history.undo().ok && digestProject(*s).text==legacy,"legacy metadata and malformed bytes survive delete undo");
    bad=spec;bad.id=3;bad.ownerKind="clip";bad.paramRef="pan";
    check(journal.commit(automation::createLane(bad)).ok,"clip owner supported");
    bad.id=4;bad.ownerKind="project";
    check(journal.commit(automation::createLane(bad)).ok,"project owner supported");

    // DF-E53: device lanes require a canonical decimal uint32 parameter id.
    s->db().exec(
        "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','test.dev','Dev','effect');"
        "INSERT INTO device_chains(id,track_id) VALUES(1,1);"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Dev')");
    automation::LaneSpec dev;
    dev.ownerKind = "device";
    dev.ownerId = 1;
    dev.valueDomain = "normalized";
    dev.defaultValue = 0.5;
    dev.minValue = 0.0;
    dev.maxValue = 1.0;
    dev.id = 10;
    dev.paramRef = "0";
    check(journal.commit(automation::createLane(dev)).ok, "device lane accepts canonical zero param_ref");
    dev.id = 11;
    dev.paramRef = "1";
    check(journal.commit(automation::createLane(dev)).ok, "device lane accepts canonical decimal param_ref");
    dev.id = 12;
    dev.paramRef = "4294967295";
    check(journal.commit(automation::createLane(dev)).ok, "device lane accepts UINT32_MAX param_ref");
    std::int64_t badId = 13;
    for (const char* nonCanonical : {"00", "01", "001", "+1", "-1", " 1", "1 ", "4294967296", "cutoff"}) {
        dev.id = badId++;
        dev.paramRef = nonCanonical;
        check(!journal.commit(automation::createLane(dev)).ok,
              "device lane refuses non-canonical or invalid param_ref");
    }
    // Undo of a deleted legacy device lane still restores stored non-canonical metadata.
    s->db().exec(
        "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,default_value) "
        "VALUES(30,'device',1,'001','normalized',0.25)");
    const auto legacyDevice = digestProject(*s).text;
    check(journal.commit(automation::deleteLane(30)).ok && history.undo().ok &&
              digestProject(*s).text == legacyDevice,
          "legacy non-canonical device param_ref survives delete undo");

    // Replay (Redo / branch switch) must still accept a legacy logged createLane with "001".
    dev.id = 31;
    dev.paramRef = "1";
    const auto replayReq = automation::createLane(dev);
    const auto committed = journal.commit(replayReq);
    check(committed.ok && !committed.seqs.empty(), "create canonical device lane before legacy replay test");
    Payload legacyPayload = replayReq.payload;
    legacyPayload["row"]["param_ref"] = "001";
    const auto encoded = encodePayload(legacyPayload);
    {
        SQLite::Statement update(s->db(), "UPDATE ops SET payload=? WHERE seq=?");
        update.bind(1, encoded.data(), static_cast<int>(encoded.size()));
        update.bind(2, committed.seqs.back());
        check(update.exec() == 1, "rewrite logged createLane payload to legacy '001'");
    }
    check(history.undo().ok, "undo device lane before replaying legacy '001'");
    check(history.redo().ok &&
              s->db().execAndGet("SELECT param_ref FROM automation_lanes WHERE id=31").getString() == "001",
          "redo replays legacy logged createLane with non-canonical '001'");

    // Promoting an Auto Filter Type lane must also rescale streams and curve
    // ranges staged in RowEdits before they exist in SQLite.
    s->db().exec(
        "INSERT INTO plugin_refs(id,format,uid,name,subtype) "
        "VALUES(2,'internal','org.adidaw.builtin.auto-filter','Auto Filter','effect');"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,1,1,2,'Auto Filter')");
    automation::LaneSpec filterType;
    filterType.id = 40;
    filterType.ownerKind = "device";
    filterType.ownerId = 2;
    filterType.paramRef = "1";
    filterType.valueDomain = "normalized";
    filterType.defaultValue = 5.0 / 9.0;
    filterType.minValue = 0.0;
    filterType.maxValue = 1.0;
    check(journal.commit(automation::createLane(filterType)).ok,
          "create unpromoted Auto Filter Type lane with no stored stream");
    {
        std::array<AutomationPoint, 2> pts{};
        pts[0].time = 0;
        pts[0].value = 1.0; // Vowel on the 10-step scale
        pts[0].curve = 2;
        pts[0].tension = 0.5f;
        pts[0].point_id = 1;
        pts[1].time = 960;
        pts[1].value = 5.0 / 9.0; // Comb on the 10-step scale
        pts[1].curve = 1;
        pts[1].point_id = 2;
        const auto encodedPts = writeStream<AutomationPoint>(
            FourCC::Automation, std::span<const AutomationPoint>(pts.data(), pts.size()));
        std::vector<std::uint8_t> raw(encodedPts.size());
        std::memcpy(raw.data(), encodedPts.data(), raw.size());
        edit::RowEdits rows(s->db());
        rows.set("automation_data", 90,
                 edit::defaultRow(s->db(), "automation_data",
                                  {{"id", 90}, {"lane_id", 40}, {"clip_id", nullptr},
                                   {"data", Payload::binary(std::move(raw))}}));
        rows.set("automation_segment_ranges", 91,
                 edit::defaultRow(s->db(), "automation_segment_ranges",
                                  {{"id", 91}, {"data_id", 90}, {"clip_id", nullptr},
                                   {"record_index", 0}, {"progress_begin", 0.2}, {"progress_end", 0.8},
                                   {"source_first", 1.0}, {"source_last", 5.0 / 9.0}}));
        filter_scale::promote(s->db(), rows, 40, 99);
        OpRequest splice;
        splice.opType = "arranger.splice";
        splice.payload = {{"id", 0}, {"changes", rows.changes()}};
        const auto promoted = journal.commit(splice);
        const auto promotedBytes = bytesAt(*s, 90);
        StreamReader<AutomationPoint> promotedReader(promotedBytes, FourCC::Automation);
        const bool pointsRescaled = promoted.ok && promotedReader.ok() && promotedReader.count() == 2 &&
            std::abs(promotedReader.at(0)->value - 0.9) < 1e-12 &&
            std::abs(promotedReader.at(1)->value - 0.5) < 1e-12;
        const bool rangeRescaled = promoted.ok &&
            std::abs(s->db().execAndGet("SELECT source_first FROM automation_segment_ranges WHERE id=91").getDouble() - 0.9) < 1e-12 &&
            std::abs(s->db().execAndGet("SELECT source_last FROM automation_segment_ranges WHERE id=91").getDouble() - 0.5) < 1e-12;
        check(promoted.ok && filter_scale::expanded(s->db(), 40) && pointsRescaled && rangeRescaled,
              "promoting an Auto Filter Type lane rescales newly staged streams and segment ranges");
        check(history.undo().ok && !filter_scale::expanded(s->db(), 40) &&
                  s->db().execAndGet("SELECT count(*) FROM automation_data WHERE id=90").getInt() == 0,
              "undoing staged Auto Filter Type promotion restores prior state");
    }
    // Staged deletion of type_11 in RowEdits and restoring a 10-step lane over a promoted lane.
    {
        const auto capturedTenStep = detail::captureRow(s->db(), "automation_lanes", "id", 40);
        check(capturedTenStep.has_value(), "capture 10-step Auto Filter Type lane row");
        edit::RowEdits promoteRows(s->db());
        filter_scale::promote(s->db(), promoteRows, 40, 100);
        OpRequest promoteReq;
        promoteReq.opType = "arranger.splice";
        promoteReq.payload = {{"id", 0}, {"changes", promoteRows.changes()}};
        check(journal.commit(promoteReq).ok && filter_scale::expanded(s->db(), 40),
              "promote Auto Filter Type lane before checking staged deletion and restore");
        edit::RowEdits removePlan(s->db());
        removePlan.set("extensions", 100, std::nullopt);
        check(!filter_scale::expanded(s->db(), 40, &removePlan),
              "filter_scale::expanded honors a staged type_11 deletion in RowEdits");
        if (capturedTenStep) {
            OpRequest restoreTen;
            restoreTen.opType = "automation.restoreLane";
            restoreTen.payload = {{"id", 40}, {"state", {{"row", *capturedTenStep}, {"data", Payload::array()}}}};
            const auto restored = journal.commit(restoreTen);
            check(restored.ok && !filter_scale::expanded(s->db(), 40),
                  "automation.restoreLane removes a stale type_11 marker when restoring a 10-step lane");
            const bool undoneRestore = restored.ok && history.undo().ok;
            check(undoneRestore && filter_scale::expanded(s->db(), 40),
                  "undoing 10-step automation.restoreLane brings back the type_11 marker");
        }
    }
}
} // namespace
int main() {
    try {run();}catch(const std::exception& e){++failures;std::printf("EXCEPTION: %s\n",e.what());}
    std::printf("%d checks, %d failures\n",checks,failures);return failures?1:0;
}
