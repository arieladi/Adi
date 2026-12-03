// SPDX-License-Identifier: AGPL-3.0-or-later
#include "temp_directory.hpp"
#include "adi/automation_edits.hpp"
#include "adi/blob.hpp"
#include "adi/digest.hpp"
#include "adi/engine/automation.hpp"
#include "adi/history.hpp"
#include "adi/store.hpp"
#include "adi/ui/automation_mode.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace {
using namespace adi;
int checks = 0, failures = 0;
void check(bool ok, const char* label) {
    ++checks; if (!ok) { ++failures; std::printf("FAIL: %s\n", label); }
}
std::unique_ptr<Store> project(const std::filesystem::path& path) {
    StoreError error = StoreError::Ok;
    auto s = Store::createEmpty(path, error);
    if (!s) throw std::runtime_error("create store");
    s->db().exec("INSERT INTO project(id,name) VALUES(1,'Automation');"
        "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Track');"
        "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(1,1,'audio',0,0,9600);"
        "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref) VALUES(2,'track',1,'volume');"
        "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base) VALUES(3,'track',1,'pan',1)");
    return s;
}
std::vector<std::byte> bytes(Store& s, std::int64_t id = 4) {
    SQLite::Statement q(s.db(), "SELECT data FROM automation_data WHERE id=?"); q.bind(1,id);
    if (!q.executeStep()) return {};
    const auto col = q.getColumn(0); const auto* b = static_cast<const std::byte*>(col.getBlob());
    return {b, b + col.getBytes()};
}
std::vector<AutomationPoint> points(Store& s) {
    const auto b = bytes(s); StreamReader<AutomationPoint> r(b, FourCC::Automation);
    const auto result = r.all();
    if (!result) throw std::runtime_error("read points");
    return *result;
}
Payload point(std::uint64_t id, std::int64_t time, double value, int curve = 1, double tension = 0) {
    return {{"id",id},{"time",time},{"value",value},{"curve",curve},{"tension",tension}};
}
void moveJournalSize() {
    using Clock = std::chrono::steady_clock;
    constexpr std::uint64_t movedId = UINT64_MAX - 7;
    constexpr std::int64_t ticksPerPoint = 960;
    constexpr double targetValue = -3.25;
    for (const std::size_t count : {2000u, 20000u}) {
        test::TempDirectory temp("automation", "move-journal");
        auto store = project(temp.path() / "move.adi");
        store->db().exec("UPDATE automation_lanes SET value_domain='real',unit='dB',min_value=-150,max_value=6 WHERE id=2");
        std::vector<AutomationPoint> original(count);
        for (std::size_t i = 0; i < count; ++i) {
            auto& record = original[i];
            record.time = static_cast<std::int64_t>(i) * ticksPerPoint;
            record.point_id = i + 1;
            record.value = -12.0;
            record.curve = 1;
        }
        const auto from = count / 4, to = 3 * count / 4;
        // Before the drag, the selected point precedes its coincident sibling.
        // Undo must reinsert it there after a drag crosses many other points.
        original[from].time = original[from + 1].time;
        original[from].point_id = movedId;
        const auto targetTime = original[to].time;
        const auto originalBytes = writeStream<AutomationPoint>(FourCC::Automation, original);
        {
            SQLite::Statement seed(store->db(), "INSERT INTO automation_data(id,lane_id,data) VALUES(4,2,?)");
            seed.bind(1, originalBytes.data(), static_cast<int>(originalBytes.size()));
            seed.exec();
        }
        const auto snapshot = engine::SnapshotBuilder::fromStore(*store);
        const auto target = ui::volumeTarget(1);
        const auto envelope = ui::envelopeOf(*snapshot, target);
        check(envelope.data && envelope.data->points.size() == count, "Arrangement sees the full automation envelope");
        OpJournal journal(*store);
        const auto before = journal.count();
        const auto start = Clock::now();
        const auto result = journal.commit(ui::moveAutomationPoint(envelope, target, movedId, targetTime, targetValue));
        const double milliseconds = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        if (!result.ok || result.seqs.size() != 1)
            throw std::runtime_error("automation drag did not commit as one op: " + result.error);
        check(journal.count() == before + 1, "Arrangement move appends exactly one journal row");
        {
            SQLite::Statement row(store->db(), "SELECT length(payload),length(inverse) FROM ops "
                                  "WHERE seq=? AND op_type='automation.movePoints'");
            row.bind(1, result.seqs.front());
            if (!row.executeStep()) throw std::runtime_error("automation move missing from the journal");
            const auto payload = row.getColumn(0).getInt64(), inverse = row.getColumn(1).getInt64();
            std::printf("SC-422 %zu points: %.2f ms, %lld payload bytes + %lld inverse bytes = %lld journal bytes\n",
                        count, milliseconds, static_cast<long long>(payload), static_cast<long long>(inverse),
                        static_cast<long long>(payload + inverse));
            check(payload > 0 && inverse > 0 && payload + inverse < 1024, "moving one point adds less than 1 KiB to the journal");
        }
        auto selected = original[from];
        selected.time = targetTime;
        selected.value = targetValue;
        original.erase(original.begin() + static_cast<std::ptrdiff_t>(from));
        original.insert(original.begin() + static_cast<std::ptrdiff_t>(to - 1), selected);
        const auto movedBytes = writeStream<AutomationPoint>(FourCC::Automation, original);
        check(bytes(*store) == movedBytes, "the drag crosses other points and preserves the destination's coincident order");
        History history(*store);
        check(history.undo().ok && bytes(*store) == originalBytes, "Undo restores the exact original bytes and coincident order");
        check(history.redo().ok && bytes(*store) == movedBytes, "Redo restores the exact moved bytes and coincident order");
    }
}
void laneBounds() {
    test::TempDirectory temp("automation", "lane-bounds");
    auto s = project(temp.path()/"bounds.adi");
    auto& db = s->db();
    OpJournal journal(*s);
    History history(*s);
    const auto legacy = automation::writePoints(4,2,nullptr,Payload::array({point(7,0,2.0)}));
    check(journal.commit(legacy).ok, "an unbounded lane admits a finite real value");
    db.exec("UPDATE automation_lanes SET min_value=0,max_value=1 WHERE id=2");
    const auto before = digestProject(*s).text;
    const auto count = journal.count();
    const OpRequest invalid[] = {
        automation::writePoints(4,2,nullptr,Payload::array({point(9,4,0.5),point(10,6,1.1)})),
        automation::movePoints(4,2,nullptr,Payload::array({point(7,4,-0.1)}))
    };
    for (const auto& request : invalid) {
        const auto result = journal.commit(request);
        check(!result.ok && result.error.find("outside the lane range") != std::string::npos &&
                  digestProject(*s).text == before && journal.count() == count,
              "one out-of-range value refuses the entire automation edit");
    }
    check(history.undo().ok && bytes(*s).empty() && history.redo().ok &&
              digestProject(*s).text == before, "old out-of-range automation still replays exactly");
    check(journal.commit(automation::movePoints(4,2,nullptr,Payload::array({point(7,4,0.0)}))).ok &&
              journal.commit(automation::writePoints(4,2,nullptr,Payload::array({point(10,6,1.0)}))).ok,
          "both included boundary values are valid for new edits");
    check(history.undo().ok && history.undo().ok && digestProject(*s).text == before,
          "correcting legacy automation can Undo back to its original bytes");
}
void run() {
    test::TempDirectory temp("automation", "edits");
    auto s = project(temp.path()/"a.adi");
    auto replay = project(temp.path()/"b.adi");
    OpJournal journal(*s), replayJournal(*replay); History history(*s);
    const auto initial = digestProject(*s).text;
    constexpr std::uint64_t wide = UINT64_MAX - 4;
    const double precise = 0.12345678901234567;
    const auto write = automation::writePoints(4,2,nullptr,Payload::array({point(wide,960,precise),point(7,0,0.0)}));
    check(journal.commit(write).ok,"native point insertion");
    check(replayJournal.commit(write).ok && bytes(*s)==bytes(*replay),"explicit IDs replay deterministically");
    const auto inserted = bytes(*s);
    const engine::AutomationProgram program(rows::readModel(*s), 48000);
    check(program.lane(2) && program.problems().empty(),"native edits compile through row model");
    check(program.lane(2) && engine::valueAt(*program.lane(2),24000)==precise,"committed double reaches engine evaluator");
    const auto p = points(*s);
    check(p.size()==2 && p[1].point_id==wide && p[1].value==precise,"uint64 identity and double value preserved");
    check(history.undo().ok && bytes(*s).empty(),"undo first creation restores absence");
    check(digestProject(*s).text==initial,"first insertion exact project undo");
    check(history.redo().ok && bytes(*s)==inserted,"redo exact bytes");
    check(journal.commit(automation::setCurve(4,2,nullptr,Payload::array({7}),5,0.75)).ok,"curve edit commits");
    check(points(*s)[0].curve==5 && points(*s)[0].tension==0.75f,"curve and tension changed");
    check(history.undo().ok && bytes(*s)==inserted,"curve exact undo");
    check(history.redo().ok,"curve redo");
    const auto shaped = bytes(*s);
    check(journal.commit(automation::movePoints(4,2,nullptr,Payload::array({point(wide,0,0.9)}))).ok,"absolute movement commits");
    check(points(*s)[1].point_id==wide && points(*s)[1].time==0,"coincident order is stable");
    check(history.undo().ok && bytes(*s)==shaped,"move restores exact order");
    check(journal.commit(automation::deletePoints(4,2,nullptr,Payload::array({wide}))).ok,"selected deletion commits");
    check(points(*s).size()==1 && points(*s)[0].point_id==7,"deletion preserves unrelated point");
    check(history.undo().ok && bytes(*s)==shaped,"delete exact undo");
    const auto stableDigest = digestProject(*s).text;
    auto refuse = [&](const OpRequest& r, const char* label) {
        check(!journal.commit(r).ok && digestProject(*s).text==stableDigest && bytes(*s)==shaped,label);
    };
    refuse(automation::deletePoints(4,2,nullptr,Payload::array({7,8})),"partial missing selection rolls back");
    refuse(automation::deletePoints(4,2,nullptr,Payload::array({7,7})),"duplicate selection refused");
    refuse(automation::deletePoints(4,2,nullptr,Payload::array()),"empty selection refused");
    refuse(automation::movePoints(4,2,nullptr,Payload::array({point(8,0,0)})),"move never inserts missing point");
    refuse(automation::writePoints(4,2,nullptr,Payload::array({point(0,0,0)})),"zero point ID refused");
    refuse(automation::writePoints(4,2,nullptr,Payload::array({point(8,-1,0)})),"negative time refused");
    refuse(automation::writePoints(4,2,nullptr,Payload::array({point(8,0,std::numeric_limits<double>::infinity())})),"nonfinite value refused");
    refuse(automation::setCurve(4,2,nullptr,Payload::array({7}),6,0),"unknown curve refused");
    refuse(automation::setCurve(4,2,nullptr,Payload::array({7}),1,1.01),"invalid tension refused");
    refuse(automation::writePoints(4,3,nullptr,Payload::array({point(8,0,0)})),"lane/data mismatch refused");
    refuse(automation::writePoints(4,2,1,Payload::array({point(8,0,0)})),"clip/data mismatch refused");
    refuse(automation::writePoints(5,2,nullptr,Payload::array({point(8,0,0)})),"duplicate addressed slot refused");
    auto overflow = automation::writePoints(4,2,nullptr,Payload::array({point(8,0,0)}));
    overflow.payload["points"][0]["time"] = UINT64_MAX;
    refuse(overflow,"int64 overflow refused before narrowing");
    check(journal.commit(automation::writePoints(5,3,1,Payload::array({point(8,1000000,0.5)}))).ok,"clip-relative nanos insertion");
    const auto nanos = bytes(*s,5); StreamReader<AutomationPoint> nr(nanos,FourCC::Automation);
    check(nr.ok() && (nr.header().flags & StreamFlags::TimeIsNanos)!=0,"new stream uses explicit lane time base");
    check(history.undo().ok && bytes(*s,5).empty(),"clip insertion undo restores slot absence");

    // Existing opaque record suffixes and trailer remain attached across sort,
    // updates and deletion. Undo must preserve the entire original blob.
    StreamHeader h{}; std::memcpy(&h,shaped.data(),sizeof h); h.rec_size=40; h.version=9; h.flags|=0x100;
    std::vector<std::byte> future(sizeof h); std::memcpy(future.data(),&h,sizeof h);
    for (std::size_t i=0;i<2;++i) {
        const auto begin=shaped.begin()+static_cast<std::ptrdiff_t>(sizeof h+i*sizeof(AutomationPoint));
        future.insert(future.end(),begin,begin+sizeof(AutomationPoint));
        future.insert(future.end(),8,static_cast<std::byte>(0xa0+i));
    }
    future.push_back(std::byte{0xcc});
    SQLite::Statement update(s->db(),"UPDATE automation_data SET data=? WHERE id=4");
    update.bind(1,future.data(),static_cast<int>(future.size())); update.exec();
    check(journal.commit(automation::movePoints(4,2,nullptr,Payload::array({point(wide,0,0.4),point(7,1920,0.6)}))).ok,"future prefix edit accepted");
    const auto moved=bytes(*s);
    check(moved.back()==std::byte{0xcc} && moved[sizeof h+32]==std::byte{0xa1} &&
        moved[sizeof h+40+32]==std::byte{0xa0},"opaque tails travel with sorted point identity");
    StreamHeader movedHeader{}; std::memcpy(&movedHeader,moved.data(),sizeof movedHeader);
    check(movedHeader.flags==h.flags && movedHeader.version==h.version && movedHeader.rec_size==40,"future header retained");
    check(history.undo().ok && bytes(*s)==future,"future stream exact undo");
    check(!journal.commit(automation::writePoints(4,2,nullptr,Payload::array({point(999,0,0)}))).ok && bytes(*s)==future,
        "future insertion refuses invented fields");
    check(journal.commit(automation::deletePoints(4,2,nullptr,Payload::array({wide}))).ok,"future record deletion");
    const auto removed=bytes(*s);
    check(removed.size()==sizeof h+40+1 && removed[sizeof h+32]==std::byte{0xa0} && removed.back()==std::byte{0xcc},"future deletion keeps survivor suffix and trailer");
    check(history.undo().ok && bytes(*s)==future,"future deletion undo");
    check(journal.commit(automation::deletePoints(4,2,nullptr,Payload::array({7,wide}))).ok,"delete all points");
    check(points(*s).empty() && !bytes(*s).empty(),"last deletion retains addressed empty stream");
    check(history.undo().ok && bytes(*s)==future,"empty stream exact undo");
    // A caller's rejected final hook rolls back both stream mutation and journal.
    CommitOptions options; options.beforeCommit=[](SQLite::Database&, std::int64_t, std::string& error) {
        error="test rejection"; return false;
    };
    const auto rejected = automation::setCurve(4,2,nullptr,Payload::array({7}),2,0);
    check(!journal.commit(std::span<const OpRequest>(&rejected,1),options).ok && bytes(*s)==future,"caller hook rolls back data");
}
// SPEC §6.3.3 (the director's report of 3 December): a Volume breakpoint dragged to the foot writes
// silence; the window's value on the line, the engine's played value and the lane's straight line agree
// across the segment from it; and the drag's Undo restores the old line.
void faderFloor() {
    test::TempDirectory temp("automation", "fader-floor");
    auto s = project(temp.path()/"floor.adi");
    s->db().exec("UPDATE automation_lanes SET value_domain='real',unit='dB',min_value=-150,max_value=6 WHERE id=2");
    OpJournal journal(*s);
    History history(*s);
    const auto volume = ui::volumeTarget(1);
    const auto send = ui::sendTarget(5, "Send A");
    check(ui::automationFloor(volume) == engine::kFaderFloorDb && volume.minimum == engine::kFaderFloorDb &&
              ui::automationFloor(send) == engine::kFaderFloorDb && send.minimum == engine::kFaderFloorDb &&
              ui::automationFloor(ui::panTarget(1)) == engine::kNoFloor &&
              ui::automationFloor(ui::activatorTarget(1)) == engine::kNoFloor,
          "floor: the window's Volume and send lanes stand on the floor the engine plays from; Pan has none");
    const double foot = ui::writtenAutomationValue(volume, volume.minimum - 30);
    check(foot == ui::kAutomationSilenceDb, "floor: a breakpoint dragged under the foot writes silence");

    constexpr std::int64_t quarter = 5765760;   // 24000 samples at 120 BPM and 48 kHz
    check(journal.commit(automation::writePoints(4,2,nullptr,
              Payload::array({point(1,0,-12.0),point(2,quarter,0.0)}))).ok, "floor: two Volume breakpoints");
    const auto before = bytes(*s);
    const auto playedAt = [&](std::int64_t sample) {
        const engine::AutomationProgram program(rows::readModel(*s), 48000);
        return program.lane(2) ? engine::valueAt(*program.lane(2), sample) : std::numeric_limits<double>::quiet_NaN();
    };
    check(std::abs(playedAt(12000) + 6.0) < 1e-12, "floor: the line from -12 dB to 0 dB plays -6 dB halfway");
    check(journal.commit(automation::movePoints(4,2,nullptr,Payload::array({point(1,0,foot)}))).ok,
          "floor: the first breakpoint goes to the foot, one edit");
    const engine::AutomationProgram program(rows::readModel(*s), 48000);
    const auto* lane = program.lane(2);
    check(lane != nullptr && program.problems().empty(), "floor: the lane compiles");
    if (lane == nullptr) return;
    engine::AutomationEnvelopeNode drawn;
    drawn.points = {{1, 0, foot, 0.f, 1, 0, {}}, {2, quarter, 0.0, 0.f, 1, 0, {}}};
    bool agree = true, straight = true;
    const auto level = [&](double value) { return ui::automationLevel(ui::automationRange(volume), value); };
    check(std::abs(level(0.0) - .94) < 1e-12 && std::abs(level(-24.0) - .50) < 1e-12 &&
              std::abs(ui::automationLevel(ui::automationRange(send), -24.0) - .50 / .94) < 1e-12,
          "fader scale: Volume matches the mixer marks and sends use the scale up to 0 dB");
    for (std::int64_t k = 1; k < 24000; k += 7) {
        const double x = static_cast<double>(k) / 24000.0;
        const double played = engine::valueAt(*lane, k);
        const double shown = ui::automationSegmentValue(foot, 0.0, x, 1, 0.f, nullptr, ui::automationFloor(volume));
        agree = agree && played == shown;
        straight = straight && std::abs(level(played) - x * level(0.0)) < 1e-12;
    }
    check(agree, "floor: the window's value on the segment is the engine's, sample by sample");
    check(straight, "floor: on the lane's scale the segment from the foot is one straight line");
    check(std::abs(ui::envelopeValue(drawn, quarter / 4, false, nullptr, 0.0, ui::automationFloor(volume)).value_or(0) + 40.125) < 1e-12 &&
              std::abs(engine::valueAt(*lane, 6000) + 40.125) < 1e-12 && engine::valueAt(*lane, 0) == foot,
          "floor: a click on the line a quarter along reads -40.125 dB, what plays there; the foot is silence");
    const auto moved = bytes(*s);
    check(history.undo().ok && bytes(*s) == before && std::abs(playedAt(12000) + 6.0) < 1e-12,
          "floor: Undo puts the breakpoint back at -12 dB and the old line plays");
    check(history.redo().ok && bytes(*s) == moved && std::abs(playedAt(12000) + 180.0 / 7.0) < 1e-12,
          "floor: Redo returns it to the foot, -25.71 dB halfway along");
}
} // namespace
int main() {
    try { run(); moveJournalSize(); laneBounds(); faderFloor(); } catch(const std::exception& e) { ++failures; std::printf("EXCEPTION: %s\n",e.what()); }
    std::printf("%d checks, %d failures\n",checks,failures); return failures ? 1 : 0;
}
